#include "clawd_prefs.h"
#include "pages.h"
#include "scenery.h"
#include "clawd_director.h"
#include "clawd_policy.h"
#include "ui.h"
#include "face.h"
#include "clawd_anim.h"
#include "mascot.h"
#include "performer.h"
#include "button_action.h"
#include "idle.h"
#include "hal/board_caps.h"
#include "hal/imu_hal.h"
#include "orientation.h"
#include <Preferences.h>
#include <Arduino.h>
#include "hal/console.h"

// Per ButtonGesture and ButtonSlot: its NVS key and default (`k1`..`k3`, `bg`).
static const char* const BTN_KEYS[BTN_GESTURE_COUNT][BTN_SLOT_COUNT] = {
    { "btn_k1", "btn_k2", "btn_k3" }, { "btn_d1", "btn_d2", "btn_d3" }, { "btn_h1", "btn_h2", "btn_h3" },
};
#define BTN_DEFAULT_TABLE { \
    { BTN_ACT_PRIMARY_DEFAULT, BTN_ACT_SECONDARY_DEFAULT, BTN_ACT_PWR_DEFAULT }, \
    { BTN_ACT_NONE, BTN_ACT_NONE, BTN_ACT_SCREEN_OFF }, \
    { BTN_ACT_NONE, BTN_ACT_NONE, BTN_ACT_POWER_OFF } }
static const int32_t BTN_DEFAULTS[BTN_GESTURE_COUNT][BTN_SLOT_COUNT] = BTN_DEFAULT_TABLE;
static int32_t btn_actions[BTN_GESTURE_COUNT][BTN_SLOT_COUNT] = BTN_DEFAULT_TABLE;
static DisplaySleepMode display_sleep = DISPLAY_SLEEP_OFF;
static ResetTimeMode reset_time = RESET_TIME_COUNTDOWN;
static int scenery_opts = SCENERY_DEFAULT;
static int screens = SCREENS_DEFAULT;

// E-paper holds its picture: there is nothing to darken, so it keeps off.
static bool display_sleep_apply(DisplaySleepMode mode) {
    if (board_caps().mono_panel || mode == display_sleep) return false;
    display_sleep = mode;
    idle_set_sleep_mode(mode);
    return true;
}

void clawd_prefs_init(void) {
    Preferences prefs;
    prefs.begin("clawdmeter", true);
    const int lively = prefs.getUChar("lively", CLAWD_LIVELINESS_DEFAULT);
    const int attn = prefs.getUChar("attn_anim", CLAWD_ATTN_ANIM_DEFAULT_S);
    const bool pace = prefs.getUChar("pace_mark", 0) != 0;
    const ResetTimeMode reset = reset_time_mode_clamp(prefs.getUChar("reset_time", RESET_TIME_COUNTDOWN));
    const int saver = prefs.getUChar("ss_min", CLAWD_SCREENSAVER_DEFAULT_MIN);
    const bool tap = prefs.getUChar("tap_face", 1) != 0;
    scenery_opts = scenery_clamp(prefs.getUChar("scenery", SCENERY_DEFAULT));
    screens = prefs.getUChar("screens", SCREENS_DEFAULT) & SCREENS_MAX;
    const bool on_pages = prefs.getUChar("page_clawd", 1) != 0;
    const DisplaySleepMode sleep = display_sleep_mode_clamp(prefs.getUChar("disp_sleep", DISPLAY_SLEEP_OFF));
    for (int g = 0; g < BTN_GESTURE_COUNT; g++)
        for (int i = 0; i < BTN_SLOT_COUNT; i++)
            btn_actions[g][i] = button_action_clamp(prefs.getInt(BTN_KEYS[g][i], BTN_DEFAULTS[g][i]), BTN_DEFAULTS[g][i]);
    prefs.end();
    director_set_liveliness(clawd_liveliness_clamp(lively));
    director_set_attn_anim(clawd_attn_anim_clamp(attn));
    pace_marker_set(pace);
    reset_time = reset;
    ui_set_reset_time(reset);
    director_set_screensaver(clawd_screensaver_clamp(saver));
    director_set_tap_face(tap);
    pages_set_clawd(on_pages);
    display_sleep_apply(sleep);
    device_console().printf("Device prefs init: liveliness %d, attention animation %d s, pace marker %s, reset time %d, screensaver %d min, "
                  "face on tap %s, display sleep %d, rotation %d, buttons 0x%lx 0x%lx 0x%lx\n",
                  clawd_liveliness(), clawd_attn_anim(), pace ? "on" : "off", (int)reset, clawd_screensaver(), tap ? "on" : "off",
                  (int)display_sleep_get(), (int)rotation_get(),
                  (unsigned long)btn_actions[BTN_PRESS][0], (unsigned long)btn_actions[BTN_PRESS][1], (unsigned long)btn_actions[BTN_PRESS][2]);
}

// The palette is kept as its `th` hex string.
void theme_prefs_load(void) {
    if (board_caps().mono_panel) return;   // 1-bit: the default palette only
    Preferences prefs;
    prefs.begin("clawdmeter", true);
    char hex[THEME_HEX_LEN + 1] = {};
    const size_t n = prefs.isKey("theme") ? prefs.getBytes("theme", hex, THEME_HEX_LEN) : 0;
    prefs.end();
    uint32_t p[TH_COUNT];
    if (n == THEME_HEX_LEN && theme_parse_hex(hex, p)) {
        theme_palette_set(p);
        clawd_anim_recolor();
        device_console().printf("Theme: %s (saved)\n", hex);
    }
    prefs.begin("clawdmeter", true);
    theme_clawd_pick_set(prefs.getUChar("clawd_col", 0));
    if (theme_clawd_pick()) clawd_anim_recolor();
    if (prefs.isKey("fable_col")) theme_fable_set((uint32_t)prefs.getInt("fable_col", (int32_t)theme_fable_hex()));
    prefs.end();
}

static void save(const char* key, uint8_t v) {
    Preferences prefs;
    prefs.begin("clawdmeter", false);
    prefs.putUChar(key, v);
    prefs.end();
}

void liveliness_set(int level) {
    level = clawd_liveliness_clamp(level);
    if (level == clawd_liveliness()) return;
    save("lively", (uint8_t)level);
    director_set_liveliness(level);
    device_console().printf("Liveliness: %d\n", level);
}

int liveliness_get(void) { return clawd_liveliness(); }

void attn_anim_set(int seconds) {
    seconds = clawd_attn_anim_clamp(seconds);
    if (seconds == clawd_attn_anim()) return;
    save("attn_anim", (uint8_t)seconds);
    director_set_attn_anim(seconds);
    device_console().printf("Attention animation: %d s\n", seconds);
}

int attn_anim_get(void) { return clawd_attn_anim(); }

static bool pace_marker = false;

void pace_marker_set(bool on) {
    ui_set_pace_marker(on);
    if (on == pace_marker) return;
    pace_marker = on;
    save("pace_mark", on ? 1 : 0);
    device_console().printf("Pace marker: %s\n", on ? "on" : "off");
}

bool pace_marker_get(void) { return pace_marker; }

void reset_time_set(ResetTimeMode mode) {
    mode = reset_time_mode_clamp(mode);
    if (mode == reset_time) return;
    reset_time = mode;
    ui_set_reset_time(mode);
    save("reset_time", (uint8_t)mode);
    device_console().printf("Reset time: %d\n", (int)mode);
}

ResetTimeMode reset_time_get(void) { return reset_time; }

void screensaver_set(int minutes) {
    minutes = clawd_screensaver_clamp(minutes);
    if (minutes == clawd_screensaver()) return;
    director_set_screensaver(minutes);
    save("ss_min", (uint8_t)minutes);
    device_console().printf("Screensaver: %d min\n", minutes);
}

int screensaver_get(void) { return clawd_screensaver(); }

void tap_face_set(bool on) {
    if (on == clawd_tap_face()) return;
    director_set_tap_face(on);
    save("tap_face", on ? 1 : 0);
    device_console().printf("Face on tap: %s\n", on ? "on" : "off");
}

bool tap_face_get(void) { return clawd_tap_face(); }

void page_clawd_set(bool on) {
    if (on == pages_clawd()) return;
    pages_set_clawd(on);
    save("page_clawd", on ? 1 : 0);
    device_console().printf("Clawd on the other screens: %s\n", on ? "on" : "off");
}

void display_sleep_set(DisplaySleepMode mode) {
    if (!display_sleep_apply(mode)) return;
    save("disp_sleep", (uint8_t)mode);
    device_console().printf("Display sleep: %d\n", (int)mode);
}

DisplaySleepMode display_sleep_get(void) { return display_sleep; }

// Volatile: the flush and touch paths read it while the serial and payload
// paths write it. A single byte, so no tearing. Set from NVS by
// rotation_init(), early in setup(), before the panel or LVGL size is fixed.
static volatile int8_t rotation = 0;

static bool rotation_ok(int ro) {
    const BoardCaps& c = board_caps();
    return orient_supported(c.orient_turns, c.orient_auto, ro);
}

void rotation_init(void) {
    const BoardCaps& c = board_caps();
    if (!c.orient_turns) { rotation = 0; return; }
    Preferences prefs;
    prefs.begin("clawdmeter", true);
    const int stored = prefs.isKey("rotation") ? prefs.getChar("rotation", -2) : -2;
    prefs.end();
    // Absent (never set, or erased by a full flash) or something this board
    // can't show (NVS from other firmware): its default. Not written back, so
    // the app's next explicit `ro` is what gets saved.
    rotation = (int8_t)orient_resolve(c.orient_turns, c.orient_auto, stored);
    if (stored != -2 && stored != rotation)
        device_console().printf("Rotation: saved %d isn't supported here, using %d\n", stored, (int)rotation);
}

bool rotation_set(int8_t ro) {
    if (!rotation_ok(ro)) {
        // Never clamp to something else: a value meant for another board, or
        // auto on a board without a sensor, leaves the current one alone.
        // `ro` rides on every payload once the app has a choice: say it once.
        static int last_refused = -99;
        if (ro != last_refused)
            device_console().printf("Rotation: %d not supported on this board, keeping %d\n", (int)ro, (int)rotation);
        last_refused = ro;
        return false;
    }
    if (ro == rotation) return true;
    rotation = ro;
    Preferences prefs;
    prefs.begin("clawdmeter", false);
    prefs.putChar("rotation", ro);
    prefs.end();
    if (ro == ROTATION_AUTO) device_console().println("Rotation: auto");
    else device_console().printf("Rotation: fixed %d deg\n", ro * 90);
    return true;
}

int8_t rotation_get(void) { return rotation; }

uint8_t display_rotation_quadrant(void) {
    const int8_t ro = rotation;
    return ro == ROTATION_AUTO ? (uint8_t)(imu_hal_rotation_quadrant() & 3)
                               : (uint8_t)(imu_hal_fixed_quadrant((uint8_t)ro) & 3);
}

uint8_t display_turn_of_quadrant(uint8_t q) {
    for (uint8_t t = 0; t < 4; t++)
        if ((imu_hal_fixed_quadrant(t) & 3) == (q & 3)) return t;
    return q & 3;
}

// Boards whose quadrant 0 is upright and whose quadrants count clockwise.
__attribute__((weak)) uint8_t imu_hal_fixed_quadrant(uint8_t turns_cw) { return turns_cw; }

static bool button_known(ButtonSlot slot, ButtonGesture g) {
    return slot >= 0 && slot < BTN_SLOT_COUNT && g >= 0 && g < BTN_GESTURE_COUNT;
}

void button_action_set(ButtonSlot slot, ButtonGesture g, int32_t action) {
    if (!button_known(slot, g)) return;
    action = button_action_clamp(action, BTN_DEFAULTS[g][slot]);
    if (action == btn_actions[g][slot]) return;
    btn_actions[g][slot] = action;
    Preferences prefs;
    prefs.begin("clawdmeter", false);
    prefs.putInt(BTN_KEYS[g][slot], action);
    prefs.end();
    static const char* const NAMES[BTN_GESTURE_COUNT] = { "press", "double press", "hold" };
    device_console().printf("Button %d %s: 0x%lx\n", (int)slot + 1, NAMES[g], (unsigned long)action);
}

int32_t button_action_get(ButtonSlot slot, ButtonGesture g) {
    return button_known(slot, g) ? btn_actions[g][slot] : (int32_t)BTN_ACT_NONE;
}

// Kept apart from the palette, as its own `fc`.
void fable_color_set(uint32_t rgb) {
    if (board_caps().mono_panel) return;   // 1-bit: no overlay to colour
    if (!theme_fable_set(rgb)) return;
    Preferences prefs;
    prefs.begin("clawdmeter", false);
    prefs.putInt("fable_col", (int32_t)theme_fable_hex());
    prefs.end();
    ui_apply_theme();
    device_console().printf("Fable colour: %06lx\n", (unsigned long)theme_fable_hex());
}

static void repaint(void) {
    ui_apply_theme();
    pages_rebuild();
    face_apply_theme();
    clawd_anim_recolor();
    mascot_repaint();
    performer_repaint();
}

void scenery_opts_set(int opts) {
    opts = scenery_clamp(opts);
    if (opts == scenery_opts) return;
    scenery_opts = opts;
    save("scenery", (uint8_t)opts);
    device_console().printf("Scenery: 0x%02x\n", opts);
}

void screens_set(int s) {
    s &= SCREENS_MAX;
    if (s == screens) return;
    const bool others = (s ^ screens) & SCREENS_ALL;
    screens = s;
    save("screens", (uint8_t)s);
    if (others) pages_rebuild();     // one that is gone goes home by itself (pages_tick)
    device_console().printf("Screens: 0x%02x\n", s);
}

int screens_get(void) { return screens; }

int scenery_opts_get(void) { return scenery_opts; }

void scenery_tick(void) {
    struct tm t;
    int fmt;
    Scenery s;
    scenery_at(scenery_opts, ui_wall_clock(&t, &fmt) ? &t : nullptr, &s);
    if (!scenery_set(s)) return;
    director_set_calm(s.calm);
    if (!board_caps().mono_panel && theme_clawd_mood_set(s.clawd)) repaint();
}

void clawd_color_next(void) {
    if (board_caps().mono_panel) return;   // 1-bit: one colour
    theme_clawd_pick_set((theme_clawd_pick() + 1) % THEME_CLAWD_PICKS);
    save("clawd_col", (uint8_t)theme_clawd_pick());
    repaint();
    device_console().printf("Clawd colour: %d (%06lx)\n", theme_clawd_pick(), (unsigned long)theme_hex(TH_CLAWD));
}

void theme_set(const uint32_t p[TH_COUNT]) {
    if (board_caps().mono_panel) return;   // 1-bit: the default palette only
    const int pick = theme_clawd_pick();
    if (!theme_palette_set(p)) return;
    if (theme_clawd_pick() != pick) save("clawd_col", 0);   // the app's new colour for him
    char hex[THEME_HEX_LEN + 1];
    theme_format_hex(p, hex);
    Preferences prefs;
    prefs.begin("clawdmeter", false);
    prefs.putBytes("theme", hex, THEME_HEX_LEN);
    prefs.end();
    repaint();
    device_console().printf("Theme: %s\n", hex);
}
