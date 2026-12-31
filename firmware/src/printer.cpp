#include "printer.h"

#include <ArduinoJson.h>
#include <stdio.h>
#include <string.h>

bool printer_parse(const char* json, PrinterState* out) {
    JsonDocument msg;
    if (deserializeJson(msg, json) != DeserializationError::Ok || !msg["on"].is<int>()) return false;
    PrinterState s = {};
    s.on = msg["on"].as<int>() != 0;
    const int stage = msg["st"] | 0;
    s.stage = (uint8_t)(stage < 0 || stage >= PRN_STAGE_COUNT ? PRN_IDLE : stage);
    s.pct = msg["pc"] | -1;
    if (s.pct > 100) s.pct = 100;
    s.mins_left = msg["rm"] | -1;
    s.layer = msg["la"] | -1;
    s.layers = msg["lt"] | -1;
    s.nozzle = msg["nz"] | -1;
    s.bed = msg["bd"] | -1;
    snprintf(s.ends, sizeof(s.ends), "%s", msg["en"] | "");
    snprintf(s.file, sizeof(s.file), "%s", msg["fi"] | "");
    snprintf(s.note, sizeof(s.note), "%s", msg["no"] | "");
    *out = s;
    return true;
}

const char* printer_stage_name(uint8_t stage) {
    static const char* const NAMES[PRN_STAGE_COUNT] = { "Offline", "Idle", "Preparing", "Printing",
                                                        "Paused", "Finished", "Stopped" };
    return stage < PRN_STAGE_COUNT ? NAMES[stage] : "";
}

void printer_time_left(const PrinterState& s, char* out, size_t n) {
    if (s.stage != PRN_RUNNING && s.stage != PRN_PAUSED) {
        snprintf(out, n, "%s", s.stage == PRN_DONE ? "Done" : "");
    } else if (s.mins_left < 0) {
        snprintf(out, n, "--");
    } else if (s.mins_left < 60) {
        snprintf(out, n, "%ldm left", (long)s.mins_left);
    } else {
        snprintf(out, n, "%ldh %02ldm left", (long)(s.mins_left / 60), (long)(s.mins_left % 60));
    }
}

void cam_rx_chunk(CamRx* rx, const uint8_t* d, size_t n) {
    if (n <= CAM_HEADER || d[0] != PRN_OP_CAMERA) return;
    const uint8_t  frame = d[1], strip = d[2] & (uint8_t)~CAM_LAST, strips = d[3];
    const uint16_t at = (uint16_t)(d[4] | d[5] << 8), len = (uint16_t)(d[6] | d[7] << 8);
    const size_t   bytes = n - CAM_HEADER;
    CamSlot* s = nullptr;
    for (CamSlot& c : rx->slot)
        if (c.state.load(std::memory_order_acquire) == CAM_FILLING) s = &c;
    if (at == 0) {
        // A strip begins; one cut short before it is given up.
        if (!s)
            for (CamSlot& c : rx->slot)
                if (c.buf && c.state.load(std::memory_order_acquire) == CAM_FREE) { s = &c; break; }
        if (!s) return;
        if (len == 0 || len > CAM_STRIP_MAX || strips == 0 || strips > CAM_STRIPS || strip >= strips) return;
        s->frame = frame;
        s->strip = strip;
        s->strips = strips;
        s->last = (d[2] & CAM_LAST) != 0;
        s->len = len;
        s->got = 0;
        s->state.store(CAM_FILLING, std::memory_order_release);
    } else if (!s || s->frame != frame || s->strip != strip || s->len != len || s->got != at) {
        return;   // a write went missing: this strip never completes
    }
    if (bytes > (size_t)(s->len - s->got)) return;
    memcpy(s->buf + s->got, d + CAM_HEADER, bytes);
    s->got = (uint16_t)(s->got + bytes);
    if (s->got == s->len) {
        s->order = ++rx->order;
        s->state.store(CAM_READY, std::memory_order_release);
    }
}

CamSlot* cam_rx_ready(CamRx* rx) {
    CamSlot* first = nullptr;
    for (CamSlot& c : rx->slot)
        if (c.state.load(std::memory_order_acquire) == CAM_READY && (!first || (int32_t)(c.order - first->order) < 0))
            first = &c;
    return first;
}

void cam_rx_free(CamSlot* s) { s->state.store(CAM_FREE, std::memory_order_release); }

void cam_size(int panel_w, int panel_h, int* w, int* h) {
    int high = panel_w * 3 / 4;
    if (high > panel_h * 3 / 4) high = panel_h * 3 / 4;
    *w = panel_w & ~1;
    *h = high / 16 * 16;
}

bool swipe_tapped(const Swipe& s, bool down) { return s.down && !down && !s.moved; }

bool swipe_step(Swipe* s, bool down, int x, int y, int panel_w) {
    if (!down) {
        *s = Swipe{};
        return false;
    }
    if (!s->down) {
        *s = Swipe{ true, false, false, x, y };
        return false;
    }
    if (s->done) return false;
    const int dx = x > s->x0 ? x - s->x0 : s->x0 - x, dy = y > s->y0 ? y - s->y0 : s->y0 - y;
    if (dx > panel_w / 20 || dy > panel_w / 20) s->moved = true;
    if (dx < panel_w / 6 || dx < dy * 2) return false;
    return s->done = true;
}
