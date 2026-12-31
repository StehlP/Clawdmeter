#include "popup.h"

#include <stdio.h>
#include <lvgl.h>

#include "brightness.h"
#include "display_geometry.h"
#include "hal/board_caps.h"
#include "layout.h"
#include "level_step.h"
#include "minimal_mode.h"
#include "sounds.h"
#include "theme.h"

#define BAR_SHOW_MS  3000UL
#define NOTE_SHOW_MS 1500UL

enum Kind { NONE, BRIGHTNESS, VOLUME, SOUNDS, POWER_OFF };

static Kind      kind = NONE;
static lv_obj_t* box = nullptr;
static lv_obj_t* title = nullptr;
static lv_obj_t* value = nullptr;
static lv_obj_t* slider = nullptr;
static uint32_t  touched_ms = 0;

static void show_value(int v) {
    char buf[8];
    snprintf(buf, sizeof(buf), kind == POWER_OFF ? "%d" : "%d%%", v);
    lv_label_set_text(value, buf);
}

static void on_slide(lv_event_t* e) {
    const bool done = lv_event_get_code(e) == LV_EVENT_RELEASED;
    const int v = (int)lv_slider_get_value(slider);
    touched_ms = lv_tick_get();
    if (kind == BRIGHTNESS) brightness_set(v, done);
    if (kind == VOLUME) {
        sounds_set_volume(v, done);
        if (done) sounds_preview();
    }
    show_value(v);
}

static lv_obj_t* make_label(const lv_font_t* font, lv_color_t color) {
    lv_obj_t* l = lv_label_create(box);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

static void make_slider(int16_t w, int16_t h, int min) {
    slider = lv_slider_create(box);
    lv_obj_remove_style_all(slider);
    lv_obj_set_size(slider, w, h);
    lv_obj_set_style_radius(slider, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, THEME_BAR_BG, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, h / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, THEME_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_slider_set_range(slider, min, 100);
    lv_obj_set_ext_click_area(slider, h);
    lv_obj_add_event_cb(slider, on_slide, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(slider, on_slide, LV_EVENT_RELEASED, nullptr);
}

// Built when shown and deleted after, so a turn or a new palette needs
// nothing here and an unused one costs no memory.
static void build(Kind k) {
    popup_hide();
    kind = k;
    const DisplayGeometry g = display_geometry();
    const Layout L = layout_compute({ g.width, g.height, board_caps().round_panel });
    const bool full = k == POWER_OFF;
    const int16_t pad = (int16_t)(g.height / 20);

    box = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(box, full ? THEME_BG : THEME_PANEL, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    if (!full) {
        lv_obj_set_style_radius(box, pad, 0);
        lv_obj_set_style_border_width(box, 2, 0);
        lv_obj_set_style_border_color(box, THEME_BAR_BG, 0);
        lv_obj_set_style_pad_all(box, pad, 0);
    }
    title = make_label(L.pair_font[1], THEME_TEXT);

    if (full) {
        lv_obj_set_size(box, g.width, g.height);
        lv_label_set_text(title, "Turning off");
        value = make_label(L.pct_font, THEME_ACCENT);
        lv_obj_t* note = make_label(L.pair_font[3], THEME_DIM);
        lv_label_set_text(note, "Let go to cancel");
        lv_obj_center(value);
        const int16_t off = (int16_t)(lv_font_get_line_height(L.pct_font) / 2 + pad);
        lv_obj_align(title, LV_ALIGN_CENTER, 0, -off - lv_font_get_line_height(L.pair_font[1]) / 2);
        lv_obj_align(note, LV_ALIGN_CENTER, 0, off + lv_font_get_line_height(L.pair_font[3]) / 2);
        return;
    }
    if (k == SOUNDS) {
        lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_center(box);
        return;
    }
    const int16_t w = (int16_t)(L.pair_w < g.width * 4 / 5 ? L.pair_w : g.width * 4 / 5);
    const int16_t line = (int16_t)lv_font_get_line_height(L.pair_font[1]);
    const int16_t bar = (int16_t)(g.height / 12 < 16 ? 16 : g.height / 12);
    const int16_t inner = (int16_t)(w - 2 * pad - 4);
    lv_obj_set_size(box, w, 3 * pad + line + bar + 4);
    lv_obj_center(box);
    value = make_label(L.pair_font[1], THEME_DIM);
    lv_obj_align(value, LV_ALIGN_TOP_RIGHT, 0, 0);
    make_slider(inner, bar, k == BRIGHTNESS ? BRIGHTNESS_MIN : VOLUME_MIN);
    lv_obj_align(slider, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_label_set_text(title, k == BRIGHTNESS ? "Brightness" : "Volume");
}

static void show_bar(Kind k, int v) {
    if (minimal_mode()) return;
    if (kind != k) build(k);
    lv_slider_set_value(slider, v, LV_ANIM_OFF);
    show_value(v);
    touched_ms = lv_tick_get();
}

void popup_brightness(void) { show_bar(BRIGHTNESS, brightness_get()); }
void popup_volume(void) { show_bar(VOLUME, sounds_volume()); }

void popup_sounds(void) {
    if (minimal_mode()) return;
    if (kind != SOUNDS) build(SOUNDS);
    lv_label_set_text(title, sounds_on() ? "Sounds on" : "Sounds off");
    touched_ms = lv_tick_get();
}

void popup_power_off(int secs) {
    if (kind != POWER_OFF) build(POWER_OFF);
    show_value(secs);
}

void popup_hide(void) {
    if (box) lv_obj_delete(box);
    box = title = value = slider = nullptr;
    kind = NONE;
}

bool popup_brightness_visible(void) { return kind == BRIGHTNESS; }
bool popup_volume_visible(void) { return kind == VOLUME; }
bool popup_takes_taps(void) { return kind == BRIGHTNESS || kind == VOLUME || kind == POWER_OFF; }

void popup_tick(void) {
    if (kind == NONE || kind == POWER_OFF) return;
    // A finger resting on the bar keeps it up.
    if (slider && lv_obj_has_state(slider, LV_STATE_PRESSED)) touched_ms = lv_tick_get();
    if (lv_tick_elaps(touched_ms) >= (kind == SOUNDS ? NOTE_SHOW_MS : BAR_SHOW_MS)) popup_hide();
}
