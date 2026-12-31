#include "brightness.h"
#include "idle.h"
#include "level_step.h"
#include <Preferences.h>
#include <Arduino.h>
#include "hal/console.h"

#define BRIGHTNESS_DEFAULT 80

static int pct = BRIGHTNESS_DEFAULT;

static void apply(void) { idle_set_awake_brightness((uint8_t)(pct * 255 / 100)); }

void brightness_init(void) {
    // `brt_idx`: one of the four levels of earlier firmware.
    static const uint8_t OLD_LEVELS[] = { 25, 50, 80, 100 };
    Preferences prefs;
    prefs.begin("clawdmeter", true);
    const uint8_t old = prefs.getUChar("brt_idx", 0xFF);
    const uint8_t fallback = old < sizeof(OLD_LEVELS) ? OLD_LEVELS[old] : BRIGHTNESS_DEFAULT;
    pct = level_clamp(prefs.getUChar("brt_pct", fallback), BRIGHTNESS_MIN);
    prefs.end();
    apply();
    device_console().printf("Brightness init: %d%%\n", pct);
}

void brightness_set(int v, bool save) {
    pct = level_clamp(v, BRIGHTNESS_MIN);
    apply();
    if (!save) return;
    Preferences prefs;
    prefs.begin("clawdmeter", false);
    prefs.putUChar("brt_pct", (uint8_t)pct);
    prefs.end();
    device_console().printf("Brightness: %d%%\n", pct);
}

void brightness_step(void) { brightness_set(level_step_up(pct), true); }

int brightness_get(void) { return pct; }
