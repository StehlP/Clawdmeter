#include "pages.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <lvgl.h>

#include "ble.h"
#include "build_info.h"
#include "clawd_director.h"
#include "clawd_prefs.h"
#include "display_geometry.h"
#include "hal/board_caps.h"
#include "hal/power_hal.h"
#include "layout.h"
#include "ota_ui.h"
#include "mascot.h"
#include "minimal_mode.h"
#include "performer.h"
#include "popup.h"
#include "printer.h"
#include "printer_screen.h"
#include "scenery_view.h"
#include "sessions_screen.h"
#include "theme.h"
#include "ui.h"

LV_FONT_DECLARE(font_styrene_28);
LV_FONT_DECLARE(font_styrene_24);
LV_FONT_DECLARE(font_styrene_20);
LV_FONT_DECLARE(font_styrene_16);
LV_FONT_DECLARE(font_styrene_14);
LV_FONT_DECLARE(font_styrene_12);
static const lv_font_t* const FONTS[] = { &font_styrene_28, &font_styrene_24, &font_styrene_20,
                                          &font_styrene_16, &font_styrene_14, &font_styrene_12 };

static Page      page = PAGE_METERS;
static lv_obj_t* sheet = nullptr;
static bool      clawd_on = true;

// The clock's digits are squares, three by five like Clawd's own pixels, so
// they fill any panel without a font of that size. Bit 14 is the top left.
static const uint16_t DIGITS[10] = { 0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF };
#define CLOCK_COLS 17   // four digits of 3, the colon, and a gap between each
#define CLOCK_ROWS 5
static lv_obj_t* digits = nullptr;
static lv_obj_t* date = nullptr;
static int       shown_min = -1;    // minutes into the day, -1 = no time yet
static int       shown_day = -1;
static int       shown_fmt = 0;

enum Row { ROW_BATTERY, ROW_BLUETOOTH, ROW_NAME, ROW_BOARD, ROW_VERSION, ROW_COUNT };
static const char* const ROW_TITLE[ROW_COUNT] = { "Battery", "Bluetooth", "Name", "Board", "Version" };
static lv_obj_t* rows[ROW_COUNT] = {};
static char      row_text[ROW_COUNT][48] = {};

static int16_t usable_w(const DisplayGeometry& g) {
    return (int16_t)(g.width * (board_caps().round_panel ? 70 : g.width < 200 ? 94 : 88) / 100);
}

static lv_obj_t* make_label(const lv_font_t* font, lv_color_t color, const char* text) {
    lv_obj_t* l = lv_label_create(sheet);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text);
    return l;
}

int pages_draw_digit(lv_layer_t* layer, char c, int x, int y, int cell, lv_color_t color) {
    const uint16_t bits = c >= '0' && c <= '9' ? DIGITS[c - '0'] : c == '%' ? 0x52A5 : 0x01C0;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = color;
    d.bg_opa = LV_OPA_COVER;
    for (int b = 0; b < 15; b++) {
        if (!(bits & (0x4000 >> b))) continue;
        const int32_t sx = x + b % 3 * cell, sy = y + b / 3 * cell;
        const lv_area_t s = { sx, sy, sx + cell - 1, sy + cell - 1 };
        lv_draw_rect(layer, &d, &s);
    }
    return 4 * cell;
}

static void draw_digits(lv_event_t* e) {
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(digits, &a);
    const int cell = lv_area_get_width(&a) / CLOCK_COLS;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = THEME_TEXT;
    d.bg_opa = LV_OPA_COVER;
    const int h = shown_fmt == 12 ? (shown_min / 60 + 11) % 12 + 1 : shown_min / 60;
    const bool one_digit = shown_min >= 0 && shown_fmt == 12 && h < 10;   // "9:05", centred without its first place
    const int x0 = a.x1 - (one_digit ? 2 * cell : 0);
    auto square = [&](int col, int row) {
        const int32_t x = x0 + col * cell, y = a.y1 + row * cell;
        const lv_area_t s = { x, y, x + cell - 1, y + cell - 1 };
        lv_draw_rect(layer, &d, &s);
    };
    square(8, 1);
    square(8, 3);
    const int v[4] = { h / 10, h % 10, shown_min % 60 / 10, shown_min % 10 };
    static const int COL[4] = { 0, 4, 10, 14 };
    for (int i = 0; i < 4; i++) {
        if (one_digit && i == 0) continue;
        // No time yet: a dash in each place.
        const uint16_t bits = shown_min < 0 ? 0x01C0 : DIGITS[v[i]];
        for (int b = 0; b < 15; b++)
            if (bits & (0x4000 >> b)) square(COL[i] + b % 3, b / 3);
    }
}

static void write_date(const struct tm* t) {
    static const char* const DAYS[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char* const MONTHS[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                          "September", "October", "November", "December" };
    const DisplayGeometry g = display_geometry();
    char text[48] = "Waiting for the time";
    const lv_font_t* font = FONTS[0];
    // The whole words in the largest size that fits; the last one shortens them.
    for (const lv_font_t* f : FONTS) {
        const bool cut = f == FONTS[sizeof(FONTS) / sizeof(FONTS[0]) - 1];
        if (t) snprintf(text, sizeof(text), cut ? "%.3s %d %.3s%s" : "%s %d %s%s", DAYS[t->tm_wday], t->tm_mday,
                        MONTHS[t->tm_mon], shown_fmt != 12 ? "" : t->tm_hour < 12 ? ", AM" : ", PM");
        font = f;
        if (layout_text_width(f, text) <= usable_w(g)) break;
    }
    lv_obj_set_style_text_font(date, font, 0);
    lv_label_set_text(date, text);
}

static void clock_update(void) {
    struct tm t;
    int fmt = 24;
    const bool known = ui_wall_clock(&t, &fmt);
    const int min = known ? t.tm_hour * 60 + t.tm_min : -1;
    const int day = known ? t.tm_yday : -1;
    if (min == shown_min && day == shown_day && fmt == shown_fmt) return;
    shown_min = min;
    shown_day = day;
    shown_fmt = fmt;
    write_date(known ? &t : nullptr);
    lv_obj_invalidate(digits);
}

// The bottom edge of the screen, where Clawd stands on the clock and the
// board's page; on a round panel the row where the glass is still wide.
static int floor_y(const DisplayGeometry& g) { return board_caps().round_panel ? g.height * 92 / 100 : g.height; }

// How far down such a page can be written.
static int free_bottom(const DisplayGeometry& g) {
    int w, h;
    return clawd_on && mascot_size(&w, &h) ? floor_y(g) - h : g.height;
}

// Clawd's floor on the page shown, and his spot on it.
static void stand_clawd(void) {
    mascot_cover(page == PAGE_SESSIONS);
    if (page == PAGE_METERS || minimal_mode()) {
        mascot_sign(director_greeting());   // an alert is in the status line
        mascot_stand(0, -1);
        performer_floor(-1);
        return;
    }
    const DisplayGeometry g = display_geometry();
    int w = 0, h = 0;
    mascot_size(&w, &h);
    int x = (g.width - w) / 2, feet = floor_y(g);
    if (page == PAGE_PRINT || page == PAGE_CAMERA) printer_seat(w, &x, &feet);
    mascot_stand(x, feet);
    performer_floor(feet);
}

static void build_clock(const DisplayGeometry& g) {
    int cell = usable_w(g) / CLOCK_COLS;
    if (cell * CLOCK_ROWS > g.height / 2) cell = g.height / 2 / CLOCK_ROWS;
    digits = lv_obj_create(sheet);
    lv_obj_remove_style_all(digits);
    lv_obj_set_size(digits, cell * CLOCK_COLS, cell * CLOCK_ROWS);
    // Clear of Clawd, who stands under the date.
    int down = -g.height / 16;
    const int over = g.height / 2 + down + cell * CLOCK_ROWS / 2 + g.height / 10 + lv_font_get_line_height(FONTS[0]) / 2
                     - free_bottom(g);
    if (over > 0) down -= over;
    lv_obj_align(digits, LV_ALIGN_CENTER, 0, down);
    lv_obj_add_event_cb(digits, draw_digits, LV_EVENT_DRAW_MAIN, nullptr);
    date = make_label(FONTS[0], THEME_DIM, "");
    lv_obj_align_to(date, digits, LV_ALIGN_OUT_BOTTOM_MID, 0, 2 * cell);
    lv_obj_set_style_text_align(date, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(date, g.width);
    lv_obj_align(date, LV_ALIGN_CENTER, 0, down + cell * CLOCK_ROWS / 2 + g.height / 10);
    shown_min = shown_day = -2;   // nothing drawn yet
    clock_update();
    scenery_build(sheet, digits, date, !board_caps().round_panel);
}

static void row_read(int r, char* out, size_t n) {
    switch (r) {
    case ROW_BATTERY: {
        const int pct = power_hal_battery_pct();
        const char* how = power_hal_is_charging() ? ", charging" : power_hal_is_vbus_in() ? ", plugged in" : "";
        if (pct < 0) snprintf(out, n, "None");
        else snprintf(out, n, "%d%%%s", pct, how);
        break;
    }
    case ROW_BLUETOOTH: snprintf(out, n, "%s", ble_get_state() == BLE_STATE_CONNECTED ? "Connected" : "Waiting"); break;
    case ROW_NAME:      snprintf(out, n, "%s", ble_get_device_name()); break;
    case ROW_BOARD:     snprintf(out, n, "%s", CLAWD_ENV); break;
    default:            snprintf(out, n, "%s", CLAWD_VERSION); break;
    }
}

static void board_update(void) {
    for (int r = 0; r < ROW_COUNT; r++) {
        char now[sizeof(row_text[0])];
        row_read(r, now, sizeof(now));
        if (strcmp(now, row_text[r]) == 0) continue;
        strcpy(row_text[r], now);
        lv_label_set_text(rows[r], now);
    }
}

static void build_board(const DisplayGeometry& g) {
    const int16_t w = usable_w(g);
    for (int r = 0; r < ROW_COUNT; r++) row_read(r, row_text[r], sizeof(row_text[r]));
    // One size for every row: the largest where the widest one fits, with
    // room for the battery's longest words.
    const lv_font_t* font = FONTS[0];
    for (const lv_font_t* f : FONTS) {
        font = f;
        const int gap = lv_font_get_line_height(f);
        int widest = layout_text_width(f, ROW_TITLE[ROW_BATTERY]) + gap + layout_text_width(f, "100%, plugged in");
        for (int r = 0; r < ROW_COUNT; r++) {
            const int need = layout_text_width(f, ROW_TITLE[r]) + gap + layout_text_width(f, row_text[r]);
            if (need > widest) widest = need;
        }
        if (widest <= w && gap * ROW_COUNT * 3 / 2 <= g.height * 4 / 5) break;
    }
    const int line = lv_font_get_line_height(font);
    int step = g.height * 7 / 10 / ROW_COUNT;
    if (step > line * 5 / 2) step = line * 5 / 2;
    const int left = (g.width - w) / 2;
    int y = (g.height - step * (ROW_COUNT - 1) - line) / 2;
    // Over Clawd's head, closer together where that takes too much.
    const int over = y + step * (ROW_COUNT - 1) + line - free_bottom(g), least = g.height * (board_caps().round_panel ? 14 : 4) / 100;
    if (over > 0) y -= over;
    if (y < least) {
        y = least;
        const int room = (free_bottom(g) - line - y) / (ROW_COUNT - 1);
        if (step > room) step = room;
    }
    for (int r = 0; r < ROW_COUNT; r++, y += step) {
        lv_obj_t* t = make_label(font, THEME_DIM, ROW_TITLE[r]);
        lv_obj_set_pos(t, left, y);
        rows[r] = make_label(font, THEME_TEXT, row_text[r]);
        const int used = layout_text_width(font, ROW_TITLE[r]) + line / 4;
        lv_label_set_long_mode(rows[r], LV_LABEL_LONG_DOT);
        lv_obj_set_size(rows[r], w - used, line);
        lv_obj_set_style_text_align(rows[r], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(rows[r], left + used, y);
    }
}

static bool page_exists(Page p);

// Two small dots at the very bottom of the printer's pages: there is another
// one, a swipe away.
static void add_dots(const DisplayGeometry& g) {
    if (!board_caps().has_touch || !page_exists(PAGE_PRINT) || !page_exists(PAGE_CAMERA)) return;
    int cam_w, cam_h;
    cam_size(g.width, g.height, &cam_w, &cam_h);
    const int d = g.height / 90 > 3 ? g.height / 90 : 3;
    const int y = g.height - (g.height - cam_h) / 14 - (d + 1) / 2;   // half way under the camera's bar
    for (int i = 0; i < 2; i++) {
        lv_obj_t* o = lv_obj_create(sheet);
        lv_obj_remove_style_all(o);
        lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(o, d, d);
        lv_obj_set_pos(o, g.width / 2 + (i ? d : -2 * d), y);
        lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(o, (page == PAGE_CAMERA) == (i == 1) ? THEME_DIM : THEME_BAR_BG, 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
}

static void build(void) {
    const DisplayGeometry g = display_geometry();
    sheet = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(sheet);
    lv_obj_set_size(sheet, g.width, g.height);
    lv_obj_clear_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(sheet, THEME_BG, 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    switch (page) {
    case PAGE_CLOCK:  build_clock(g); break;
    case PAGE_SESSIONS: sessions_build(sheet); break;
    case PAGE_PRINT:  printer_build_progress(sheet); break;
    case PAGE_CAMERA: printer_build_camera(sheet); break;
    default:          build_board(g); break;
    }
    if (page == PAGE_PRINT || page == PAGE_CAMERA) add_dots(g);
}

void pages_rebuild(void) {
    scenery_unbuild();
    sessions_unbuild();
    if (sheet) lv_obj_delete(sheet);
    sheet = digits = date = nullptr;
    for (lv_obj_t*& r : rows) r = nullptr;
    printer_unbuild();
}

void pages_home(void) {
    page = PAGE_METERS;
    pages_rebuild();
}

static bool page_exists(Page p) {
    static const uint8_t SCREEN[PAGE_COUNT] = { 0, SCREEN_SESSIONS, SCREEN_CLOCK, SCREEN_BOARD, SCREEN_PRINT, SCREEN_CAMERA };
    if (p != PAGE_METERS && !(screens_get() & SCREEN[p])) return false;
    return p == PAGE_SESSIONS ? sessions_present() : p == PAGE_PRINT ? printer_present() : p == PAGE_CAMERA ? printer_has_camera() : true;
}

void pages_next(void) {
    if (minimal_mode()) return;
    // The printer's two are one stop: a swipe swaps them, where there is touch.
    do page = (Page)((page + 1) % PAGE_COUNT);
    while (!page_exists(page) || (page == PAGE_CAMERA && board_caps().has_touch && page_exists(PAGE_PRINT)));
    pages_rebuild();
}

Page pages_shown(void) { return page; }

void pages_set_clawd(bool on) {
    clawd_on = on;
    pages_rebuild();   // the pages make room for him
}
bool pages_clawd(void) { return clawd_on; }

bool pages_hide_mascot(void) { return page == PAGE_SESSIONS || (page != PAGE_METERS && !clawd_on); }
bool pages_clawd_gone(void) { return page != PAGE_SESSIONS || sessions_clawd_gone(); }

bool pages_take_touch(void) { return page == PAGE_SESSIONS || page == PAGE_PRINT || page == PAGE_CAMERA; }
bool pages_hold_face(void) { return page == PAGE_SESSIONS ? sessions_busy() : pages_take_touch() && printer_busy(); }

// A sideways swipe swaps the print and the camera; a tap is a planet's, or Clawd's.
static void swipe_tick(void) {
    static Swipe swipe;
    static bool on_page = false;       // the finger went down on the page itself, no face over it
    lv_indev_t* indev = lv_indev_get_next(nullptr);
    if (!indev || !pages_take_touch()) {
        swipe = Swipe{};
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    const bool down = lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED;
    if (down && !swipe.down) on_page = director_room() == ROOM_METERS && !performer_visible();
    if (swipe_tapped(swipe, down) && !popup_takes_taps() && !ota_ui_visible()) {
        if (page == PAGE_SESSIONS && on_page && sessions_tap(swipe.x0, swipe.y0)) director_page_tap_taken();
        else director_page_tap(swipe.x0);
    }
    if (!swipe_step(&swipe, down, p.x, p.y, display_geometry().width) || popup_takes_taps() || ota_ui_visible()) return;
    if (page == PAGE_SESSIONS) return;
    const Page other = page == PAGE_PRINT ? PAGE_CAMERA : PAGE_PRINT;
    if (!page_exists(other)) return;
    page = other;
    pages_rebuild();
}

void pages_tick(void) {
    swipe_tick();
    printer_tick(page == PAGE_CAMERA && sheet);
    sessions_tick(page == PAGE_SESSIONS && sheet && !minimal_mode());
    if (page == PAGE_METERS) { stand_clawd(); return; }
    if (minimal_mode() || !page_exists(page)) { pages_home(); stand_clawd(); return; }
    if (!sheet) build();
    // Clawd's actors raise themselves on this screen. Taken off the pages, the
    // sheet stays over them, but for a scene a button asked for, or while he
    // holds up an alert.
    mascot_sign(ui_alert_shown() ? ui_alert_message() : director_greeting());
    const bool playing = director_playing();
    const bool own = page == PAGE_SESSIONS;          // he is drawn there, the mascot covered
    if (clawd_on || own || ui_alert_shown() || mascot_in_attention()) {
        mascot_over(sheet);
    } else {
        const int32_t top = (int32_t)lv_obj_get_child_count(lv_screen_active()) - 1;
        if (lv_obj_get_index(sheet) < top - (playing ? 1 : 0)) lv_obj_move_foreground(sheet);
    }
    if (clawd_on || own || playing) performer_over(sheet);
    if (page == PAGE_CLOCK) { clock_update(); scenery_step(); }
    else if (page == PAGE_BOARD) board_update();
    else if (own) {}
    else printer_update();
    stand_clawd();   // last: his spot follows what is written there
}
