#include "../../hal/driver_instance.h"
#include "../../clawd_prefs.h"
#include "../../hal/touch_hal.h"
#include "../../rotation_transition.h"
#include "board.h"
#include "../../hal/imu_hal.h"
#include <Arduino.h>
#include <Wire.h>
#include <TouchDrvCST.hpp>

namespace CLAWD_BOARD {

static volatile bool     touch_data_ready = false;
static volatile bool     touch_pressed = false;
static volatile uint16_t touch_x = 0;
static volatile uint16_t touch_y = 0;

static void IRAM_ATTR touch_isr(void) {
    touch_data_ready = true;
}

void touch_hal_init(void) {
    auto& touch = driver_instance<TouchDrvCST92xx>();
    touch.setPins(TP_RST, TP_INT);
    // No pins: board_init() already started Wire, and SensorLib would
    // call Wire.setPins() on the running bus (an [E] log line).
    if (!touch.begin(Wire, CST9220_ADDR)) {
        Serial.println("Touch init failed");
        return;
    }
    touch.setMaxCoordinates(LCD_WIDTH, LCD_HEIGHT);
    touch.setSwapXY(true);
    touch.setMirrorXY(true, false);
    pinMode(TP_INT, INPUT_PULLUP);
    attachInterrupt(TP_INT, touch_isr, FALLING);
    Serial.println("Touch init OK");
}

// display.cpp rotates LVGL's strips in software (rotate_strip), but the
// CST9220 keeps reporting in one frame. With the swap and mirror above that is
// the picture in quadrant 3 (upright on the desk stand, as on the C6 2.16),
// not the panel's own: undo that turn, then rotate_strip's.
static void to_display_frame(uint16_t* x, uint16_t* y) {
    const uint16_t N = LCD_WIDTH - 1;   // square panel
    const uint16_t bx = *x > N ? N : *x, by = *y > N ? N : *y;
    const uint16_t tx = by, ty = N - bx;   // on the panel
    switch (rotation_transition_shown()) {
    case 1: *x = ty;     *y = N - tx; break;   // drawn (x,y) -> (N-y, x)
    case 2: *x = N - tx; *y = N - ty; break;   // drawn (x,y) -> (N-x, N-y)
    case 3: *x = N - ty; *y = tx;     break;   // drawn (x,y) -> (y, N-x)
    default: *x = tx; *y = ty; break;
    }
}

void touch_hal_read(uint16_t* x, uint16_t* y, bool* pressed) {
    auto& touch = driver_instance<TouchDrvCST92xx>();
    if (touch_data_ready) {
        touch_data_ready = false;
        const TouchPoints &pts = touch.getTouchPoints();
        if (pts.hasPoints()) {
            touch_pressed = true;
            touch_x = pts.getPoint(0).x;
            touch_y = pts.getPoint(0).y;
        } else {
            touch_pressed = false;
        }
    }
    *x = touch_x;
    *y = touch_y;
    to_display_frame(x, y);
    *pressed = touch_pressed;
}

}  // namespace CLAWD_BOARD
