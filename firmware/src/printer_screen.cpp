#include "printer_screen.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <mutex>
#include <stdio.h>
#include <string.h>
#if LV_USE_TJPGD
#include <src/libs/tjpgd/tjpgd.h>
#endif

#include "ble.h"
#include "display_geometry.h"
#include "hal/board_caps.h"
#include "hal/console.h"
#include "idle.h"
#include "layout.h"
#include "ota_ui.h"
#include "pages.h"
#include "printer.h"
#include "theme.h"

LV_FONT_DECLARE(font_styrene_48);
LV_FONT_DECLARE(font_styrene_28);
LV_FONT_DECLARE(font_styrene_24);
LV_FONT_DECLARE(font_styrene_20);
LV_FONT_DECLARE(font_styrene_16);
LV_FONT_DECLARE(font_styrene_14);
LV_FONT_DECLARE(font_styrene_12);

// ---- What the app said ----
static PrinterState state = {};
static std::mutex   inbox_lock;
static char         inbox[PRN_STATE_MAX + 1];
static bool         inbox_full = false;
static bool         changed = false;

static bool linked(void) { return ble_get_state() == BLE_STATE_CONNECTED; }
// Without the computer nothing about the printer is known.
static uint8_t stage_now(void) { return linked() ? state.stage : (uint8_t)PRN_OFF; }

bool printer_present(void) { return state.on; }
bool printer_busy(void) {
    const uint8_t s = stage_now();
    return s == PRN_RUNNING || s == PRN_PAUSED || s == PRN_PREPARING;
}

// ---- Camera pictures ----
#define CAM_ASK_MS   3000    // asked again this often while shown
#define CAM_STALE_MS 10000   // a picture older than this isn't "now"

static CamRx     rx;
static uint16_t* pixels = nullptr;
static int       cam_w = 0, cam_h = 0;
static bool      have_picture = false;
static uint32_t  picture_ms = 0;
static bool      asked = false;
static uint32_t  asked_ms = 0;
static std::atomic<bool> listening{false};

#if LV_USE_TJPGD
#define JPEG_POOL 4096
static uint8_t* jpeg_pool = nullptr;
static uint8_t  strips_held = 0, strips_new = 0;   // in the picture; not drawn yet

struct JpegIn {
    const uint8_t* at;
    size_t         left;
    uint16_t*      out;      // the strip's first pixel
    int            w;
};

static size_t jpeg_read(JDEC* jd, uint8_t* to, size_t n) {
    JpegIn* in = (JpegIn*)jd->device;
    if (n > in->left) n = in->left;
    if (to) memcpy(to, in->at, n);
    in->at += n;
    in->left -= n;
    return n;
}

static int jpeg_write(JDEC* jd, void* data, JRECT* r) {
    const JpegIn* in = (const JpegIn*)jd->device;
    const uint8_t* p = (const uint8_t*)data;   // blue, green, red
    for (int y = r->top; y <= r->bottom; y++) {
        uint16_t* o = in->out + y * in->w + r->left;
        for (int x = r->left; x <= r->right; x++, p += 3)
            *o++ = (uint16_t)((p[2] & 0xF8) << 8 | (p[1] & 0xFC) << 3 | p[0] >> 3);
    }
    return 1;
}

static bool decode_strip(const CamSlot& s, uint16_t* to) {
    const int y0 = s.strip * CAM_STRIP_H;
    JpegIn in = { s.buf, s.len, to + y0 * cam_w, cam_w };
    JDEC jd;
    if (jd_prepare(&jd, jpeg_read, jpeg_pool, JPEG_POOL, &in) != JDR_OK) return false;
    // The buffer is this size: a picture for another one never lands in it.
    if (jd.width != cam_w || jd.height > CAM_STRIP_H || y0 + jd.height > cam_h) return false;
    if (s.strip + 1 < s.strips ? jd.height != CAM_STRIP_H : y0 + jd.height != cam_h) return false;
    return jd_decomp(&jd, jpeg_write, 0) == JDR_OK;
}

static bool camera_memory(int w, int h) {
    if (w == cam_w && h == cam_h) return pixels != nullptr;
    heap_caps_free(pixels);
    pixels = (uint16_t*)heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM);
    bool ok = pixels != nullptr;
    for (CamSlot& s : rx.slot) {
        if (!s.buf) s.buf = (uint8_t*)heap_caps_malloc(CAM_STRIP_MAX, MALLOC_CAP_SPIRAM);
        ok = ok && s.buf;
    }
    if (!jpeg_pool) jpeg_pool = (uint8_t*)heap_caps_malloc(JPEG_POOL, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    cam_w = w;
    cam_h = h;
    have_picture = false;
    strips_held = strips_new = 0;
    if (ok && jpeg_pool) return true;
    heap_caps_free(pixels);
    pixels = nullptr;
    device_console().println("printer: no memory for the camera");
    return false;
}

// One strip a loop, so buttons and touch stay quick. True once a picture is
// whole: `strips_new` are the ones to redraw. A strip lands in the picture
// shown, which isn't redrawn before the last one is in.
static bool camera_take(uint32_t gap_ms) {
    static uint32_t gap = 0;            // the longest wait between two loops since the last answer
    if (gap_ms > gap) gap = gap_ms;
    CamSlot* s = cam_rx_ready(&rx);
    if (!s) return false;
    const uint8_t frame = s->frame, strip = s->strip, strips = s->strips;
    const bool last = s->last;
    const uint32_t from = millis();
    const bool ok = decode_strip(*s, pixels);
    if (ok) {
        strips_new |= (uint8_t)(1 << strip);
        strips_held |= (uint8_t)(1 << strip);
    }
    cam_rx_free(s);
    // One that can't be read isn't answered: the app counts it lost and its log shows it.
    if (ok) ble_send_camera_ack(frame, strip, millis() - from, gap);
    gap = 0;
    if (!last || strips_held != (uint8_t)((1u << strips) - 1)) return false;
    have_picture = true;
    picture_ms = millis();
    return true;
}

static void camera_redraw(lv_obj_t* on) {
    lv_area_t a;
    lv_obj_get_coords(on, &a);
    const int32_t top = a.y1;
    for (int i = 0; i < CAM_STRIPS; i++) {
        if (!(strips_new & (1 << i))) continue;
        a.y1 = top + i * CAM_STRIP_H;
        a.y2 = a.y1 + CAM_STRIP_H - 1;
        lv_obj_invalidate_area(on, &a);
    }
    strips_new = 0;
}
#endif

bool printer_has_camera(void) {
#if LV_USE_TJPGD
#ifdef ARDUINO
    return state.on && heap_caps_get_total_size(MALLOC_CAP_SPIRAM) != 0;
#else
    return state.on;
#endif
#else
    return false;
#endif
}

void printer_on_frame(const uint8_t* d, size_t n) {
    if (n < 2) return;
    if (d[0] == PRN_OP_CAMERA) {
        if (listening.load(std::memory_order_acquire)) cam_rx_chunk(&rx, d, n);
    } else if (d[0] == PRN_OP_STATE && n - 1 <= PRN_STATE_MAX) {
        std::lock_guard<std::mutex> hold(inbox_lock);
        memcpy(inbox, d + 1, n - 1);
        inbox[n - 1] = '\0';
        inbox_full = true;
    }
}

// ---- The pages ----
static const lv_font_t* const FONTS[] = { &font_styrene_28, &font_styrene_24, &font_styrene_20,
                                          &font_styrene_16, &font_styrene_14, &font_styrene_12 };
static const int FONT_COUNT = sizeof(FONTS) / sizeof(FONTS[0]);

static lv_obj_t *stage_lbl, *file_lbl, *left_lbl, *ends_lbl, *cell_val[3], *picture, *wait_lbl;
static lv_obj_t *number, *bar;
static lv_image_dsc_t picture_dsc;
static bool on_camera = false;
static int  bar_x = 0, bar_y = 0, bar_w = 0, num_cell = 0;
static int  shown_link = -1;

static lv_color_t stage_color(uint8_t s) {
    switch (s) {
    case PRN_RUNNING: case PRN_PREPARING: return THEME_ACCENT;
    case PRN_DONE:   return THEME_GREEN;
    case PRN_PAUSED: return THEME_AMBER;
    case PRN_FAILED: return THEME_RED;
    default:         return THEME_DIM;
    }
}

static int pct_now(void) {
    const uint8_t s = stage_now();
    return s == PRN_OFF || s == PRN_IDLE ? -1 : state.pct;
}

// The largest of the fonts where `text` fits `w` and a line fits `h`.
static const lv_font_t* fit(const char* text, int w, int h) {
    for (const lv_font_t* f : FONTS)
        if (lv_font_get_line_height(f) <= h && layout_text_width(f, text) <= w) return f;
    return FONTS[FONT_COUNT - 1];
}

static lv_obj_t* label(lv_obj_t* on, const lv_font_t* f, lv_color_t c, int x, int y, int w, lv_text_align_t align) {
    lv_obj_t* l = lv_label_create(on);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, lv_font_get_line_height(f));
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t* box(lv_obj_t* on, int x, int y, int w, int h) {
    lv_obj_t* o = lv_obj_create(on);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    return o;
}

static void put(lv_obj_t* l, const char* text) {
    if (l && strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

// "62%", or "--".
static void number_text(char text[8]) {
    const int pct = pct_now();
    if (pct < 0) snprintf(text, 8, "--");
    else snprintf(text, 8, "%d%%", pct);
}

// It in the clock's square digits.
static void draw_number(lv_event_t* e) {
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(number, &a);
    const int cell = lv_area_get_height(&a) / 5;
    char text[8];
    number_text(text);
    int x = a.x1;
    for (const char* c = text; *c; c++) x += pages_draw_digit(layer, *c, x, a.y1, cell, THEME_TEXT);
}

static void draw_bar(lv_event_t* e) {
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(bar, &a);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_opa = LV_OPA_COVER;
    d.bg_color = THEME_BAR_BG;
    lv_draw_rect(layer, &d, &a);
    const int pct = pct_now(), h = lv_area_get_height(&a);
    if (pct <= 0) return;
    int w = lv_area_get_width(&a) * pct / 100;
    if (w < h) w = h;
    a.x2 = a.x1 + w - 1;
    d.bg_color = stage_color(stage_now());
    lv_draw_rect(layer, &d, &a);
}

static void add_bar(lv_obj_t* sheet, int x, int y, int w, int h) {
    bar = box(sheet, x, y, w, h);
    bar_x = x, bar_y = y, bar_w = w;
    lv_obj_add_event_cb(bar, draw_bar, LV_EVENT_DRAW_MAIN, nullptr);
}

static void add_number(lv_obj_t* sheet, int x, int y, int cell) {
    num_cell = cell;
    number = box(sheet, x, y, cell * 16, cell * 5);   // "100%" is 15 wide
    lv_obj_add_event_cb(number, draw_number, LV_EVENT_DRAW_MAIN, nullptr);
}

void printer_build_progress(lv_obj_t* sheet) {
    on_camera = false;
    const DisplayGeometry g = display_geometry();
    const bool round = board_caps().round_panel;
    const int w = g.width * (round ? 74 : g.width < 200 ? 94 : 88) / 100, x = (g.width - w) / 2;
    const int top = g.height * (round ? 17 : 7) / 100, high = g.height - 2 * top;
    // Head, file, number, bar and, where there is room for them, the cells.
    const bool cells = g.height >= 200 && g.width >= 200;
    const bool stacked = w < 220;                      // the time under the number, not beside it
    const lv_font_t* head = fit("Printer Preparing", w * 9 / 10, high / 9);
    const lv_font_t* small = fit("Applique_platine_v2", w, high / 11);
    const int head_h = lv_font_get_line_height(head), small_h = lv_font_get_line_height(small);
    lv_obj_t* title = label(sheet, head, THEME_TEXT, x, top, w / 2, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text(title, "Printer");
    stage_lbl = label(sheet, head, THEME_DIM, x + w / 2, top, w - w / 2, LV_TEXT_ALIGN_RIGHT);
    file_lbl = label(sheet, small, THEME_DIM, x, top + head_h + small_h / 4, w, LV_TEXT_ALIGN_LEFT);

    int bottom = top + high;
    if (cells) {
        static const char* const NAMES[3] = { "Layer", "Nozzle", "Bed" };
        const int gap = w / 40 + 2;
        // The layers need the most room.
        const int layer_w = (w - 2 * gap) * 44 / 100, rest = (w - 2 * gap - layer_w) / 2;
        const lv_font_t* val = fit("9999 / 9999", layer_w - 2 * gap, high / 11);
        const lv_font_t* cap = fit("Nozzle", rest - 2 * gap, high / 14);
        const int cell_h = lv_font_get_line_height(val) + lv_font_get_line_height(cap) + 2 * gap;
        int cx = x;
        for (int i = 0; i < 3; i++) {
            const int cw = i == 0 ? layer_w : rest;
            lv_obj_t* c = box(sheet, cx, bottom - cell_h, cw, cell_h);
            lv_obj_set_style_bg_color(c, THEME_PANEL, 0);
            lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(c, gap, 0);
            lv_obj_t* n = label(c, cap, THEME_DIM, gap, gap, cw - 2 * gap, LV_TEXT_ALIGN_LEFT);
            lv_label_set_text(n, NAMES[i]);
            cell_val[i] = label(c, val, THEME_TEXT, gap, cell_h - gap - lv_font_get_line_height(val), cw - 2 * gap,
                                LV_TEXT_ALIGN_LEFT);
            cx += cw + gap;
        }
        bottom -= cell_h + high / 22;
    }
    const int bar_h = g.height / 26 > 6 ? g.height / 26 : 6;
    add_bar(sheet, x, bottom - bar_h, w, bar_h);
    bottom -= bar_h + high / 22;

    // The number and the time share what is left.
    const int y0 = top + head_h + small_h * 5 / 4, room = bottom - y0;
    const int num_w = stacked ? w : w * 56 / 100;
    int cell = num_w / 15;
    const int num_room = stacked ? room - small_h * 5 / 4 : room;
    if (cell * 5 > num_room * 9 / 10) cell = num_room * 9 / 50;
    if (cell < 2) cell = 2;
    if (stacked) {
        const int y = y0 + (num_room - cell * 5) / 2;
        add_number(sheet, x, y, cell);
        left_lbl = label(sheet, small, THEME_TEXT, x, bottom - small_h, w, LV_TEXT_ALIGN_LEFT);
    } else {
        add_number(sheet, x, bottom - cell * 5 - (num_room - cell * 5) / 3, cell);
        const int tx = x + num_w, tw = w - num_w;
        const lv_font_t* f = fit("23h 59m left", tw, room / 3);
        const int lh = lv_font_get_line_height(f), sh = small_h;
        const int ty = bottom - (num_room - cell * 5) / 3 - (cell * 5 + lh + sh) / 2;
        left_lbl = label(sheet, f, THEME_TEXT, tx, ty, tw, LV_TEXT_ALIGN_RIGHT);
        ends_lbl = label(sheet, small, THEME_DIM, tx, ty + lh, tw, LV_TEXT_ALIGN_RIGHT);
    }
    changed = true;
    printer_update();
}

void printer_build_camera(lv_obj_t* sheet) {
#if LV_USE_TJPGD
    on_camera = true;
    const DisplayGeometry g = display_geometry();
    int w, h;
    cam_size(g.width, g.height, &w, &h);
    const bool ok = camera_memory(w, h);
    lv_obj_t* frame = box(sheet, 0, 0, w, h);
    lv_obj_set_style_bg_color(frame, THEME_PANEL, 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    picture_dsc = {};
    picture_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    picture_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    picture_dsc.header.w = w;
    picture_dsc.header.h = h;
    picture_dsc.header.stride = w * 2;
    picture_dsc.data_size = (uint32_t)w * h * 2;
    picture_dsc.data = (const uint8_t*)pixels;
    picture = lv_image_create(sheet);
    lv_obj_set_pos(picture, 0, 0);
    lv_obj_add_flag(picture, LV_OBJ_FLAG_HIDDEN);
    if (ok) lv_image_set_src(picture, &picture_dsc);
    const lv_font_t* wf = fit("Turn on LAN Mode Liveview", w * 8 / 10, h / 6);
    wait_lbl = label(sheet, wf, THEME_DIM, w / 10, (h - lv_font_get_line_height(wf)) / 2, w * 8 / 10,
                     LV_TEXT_ALIGN_CENTER);

    // Under it: the share, the time and the bar.
    const int left = g.height - h;
    const int uw = g.width * (board_caps().round_panel ? 50 : g.width < 200 ? 94 : 90) / 100, x = (g.width - uw) / 2;
    const int bar_h = left / 9 > 5 ? left / 9 : 5, pad = left / 7;
    const int num_h = left - bar_h - 3 * pad;
    int cell = num_h / 5;
    if (cell * 15 > uw / 2) cell = uw / 30;
    if (cell < 2) cell = 2;
    add_number(sheet, x, h + pad + (num_h - cell * 5) / 2, cell);
    const lv_font_t* f = fit("23h 59m left", uw - cell * 16, num_h * 6 / 10);
    left_lbl = label(sheet, f, THEME_TEXT, x + cell * 16, h + pad + (num_h - lv_font_get_line_height(f)) / 2,
                     uw - cell * 16, LV_TEXT_ALIGN_RIGHT);
    add_bar(sheet, x, h + 2 * pad + num_h, uw, bar_h);
    changed = true;
    printer_update();
#else
    (void)sheet;
#endif
}

void printer_seat(int w, int* x, int* feet) {
    if (!bar || !number) return;
    *feet = bar_y;
    int time_w = 0;
    lv_obj_t* const lines[] = { left_lbl, ends_lbl };
    for (lv_obj_t* l : lines) {
        if (!l) continue;
        const int lw = layout_text_width(lv_obj_get_style_text_font(l, LV_PART_MAIN), lv_label_get_text(l));
        if (lw > time_w) time_w = lw;
    }
    if (!on_camera && !ends_lbl) {   // the time is under the number, at the left
        *x = bar_x + bar_w - w;
        return;
    }
    char text[8];
    number_text(text);
    const int from = bar_x + ((int)strlen(text) * 4 - 1) * num_cell, to = bar_x + bar_w - time_w;
    *x = (from + to - w) / 2;
}

void printer_unbuild(void) {
    stage_lbl = file_lbl = left_lbl = ends_lbl = picture = wait_lbl = number = bar = nullptr;
    for (lv_obj_t*& c : cell_val) c = nullptr;
    on_camera = false;
}

void printer_update(void) {
    if (!bar) return;
    if ((int)linked() != shown_link) {
        shown_link = linked();
        changed = true;
    }
    if (picture) {
        const bool fresh = have_picture && millis() - picture_ms < CAM_STALE_MS;
        if (fresh == lv_obj_has_flag(picture, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_set_flag(picture, LV_OBJ_FLAG_HIDDEN, !fresh);
            lv_obj_set_flag(wait_lbl, LV_OBJ_FLAG_HIDDEN, fresh);
        }
        put(wait_lbl, !linked() ? "Computer not connected" : !pixels ? "Not enough memory"
                      : state.note[0] ? state.note : "Waiting for the camera");
    }
    if (!changed) return;
    changed = false;
    const uint8_t s = stage_now();
    char text[48];
    lv_obj_invalidate(number);
    lv_obj_invalidate(bar);
    printer_time_left(state, text, sizeof(text));
    const bool timed = s == PRN_RUNNING || s == PRN_PAUSED;
    // The camera page has no head: the stage takes the time's place there.
    if (s == PRN_PAUSED && on_camera) snprintf(text, sizeof(text), "Paused");
    else if (!timed) snprintf(text, sizeof(text), "%s", on_camera ? printer_stage_name(s) : s == PRN_DONE ? "Done" : "");
    put(left_lbl, text);
    if (on_camera) {
        lv_obj_set_style_text_color(left_lbl, timed && s != PRN_PAUSED ? THEME_TEXT : stage_color(s), 0);
        return;
    }
    lv_obj_set_style_text_color(stage_lbl, stage_color(s), 0);
    put(stage_lbl, printer_stage_name(s));
    put(file_lbl, !linked() ? "Computer not connected" : s == PRN_OFF && state.note[0] ? state.note
                  : s == PRN_OFF ? "Not reachable" : state.file);
    if (s == PRN_PAUSED) snprintf(text, sizeof(text), "Check it");
    else if (s == PRN_RUNNING && state.ends[0]) snprintf(text, sizeof(text), "Ends %s", state.ends);
    else text[0] = '\0';
    put(ends_lbl, text);
    if (!cell_val[0]) return;
    if (s == PRN_OFF || state.layer < 0 || state.layers <= 0) snprintf(text, sizeof(text), "--");
    else snprintf(text, sizeof(text), "%d / %d", state.layer, state.layers);
    put(cell_val[0], text);
    const int16_t temp[2] = { state.nozzle, state.bed };
    for (int i = 0; i < 2; i++) {
        if (s == PRN_OFF || temp[i] < 0) snprintf(text, sizeof(text), "--");
        else snprintf(text, sizeof(text), "%d C", temp[i]);
        put(cell_val[i + 1], text);
    }
}

void printer_tick(bool camera_shown) {
    char json[sizeof(inbox)];
    bool got = false;
    {
        std::lock_guard<std::mutex> hold(inbox_lock);
        if (inbox_full) {
            memcpy(json, inbox, sizeof(json));
            inbox_full = false;
            got = true;
        }
    }
    if (got && printer_parse(json, &state)) changed = true;

#if LV_USE_TJPGD
    static uint32_t looped = 0;
    const uint32_t gap = millis() - looped;
    looped = millis();
    const bool want = camera_shown && pixels && linked() && !idle_is_asleep() && !ota_ui_visible();
    listening.store(want, std::memory_order_release);
    if (want) {
        if (!asked) ble_camera_link(true);
        if (!asked || millis() - asked_ms >= CAM_ASK_MS) {
            asked = true;
            asked_ms = millis();
            ble_send_camera(cam_w, cam_h);
        }
        if (camera_take(gap) && picture) camera_redraw(picture);
    } else {
        if (asked) {
            ble_send_camera(0, 0);
            ble_camera_link(false);
        }
        asked = false;
        have_picture = false;
        strips_held = strips_new = 0;
        while (CamSlot* s = cam_rx_ready(&rx)) cam_rx_free(s);
    }
#else
    (void)camera_shown;
#endif
}
