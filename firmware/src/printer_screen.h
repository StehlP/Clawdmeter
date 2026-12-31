#pragma once
#include <stddef.h>
#include <stdint.h>
#include <lvgl.h>

// The two printer pages (pages.h): the print's progress and the camera. They
// exist while the app has a printer set; the camera only where there is
// PSRAM for its pictures. The board asks for pictures ({"cam":[w,h,mtu]}) only
// while the camera page is lit, so nothing streams behind another screen.

void printer_on_frame(const uint8_t* data, size_t n);   // from the Bluetooth task
void printer_tick(bool camera_shown);                   // every loop, from pages_tick()

bool printer_present(void);
bool printer_has_camera(void);
bool printer_busy(void);          // a print is running or paused: worth keeping in sight

// Drawn by pages.cpp, as the clock's digits are.
// One character of the square digits ("0".."9", "-", "%") at x, y; returns
// how far the next one is.
int pages_draw_digit(lv_layer_t* layer, char c, int x, int y, int cell, lv_color_t color);

void printer_build_progress(lv_obj_t* sheet);
void printer_build_camera(lv_obj_t* sheet);
// Where Clawd, `w` wide, stands on the page built: on its bar, between the
// number and the time.
void printer_seat(int w, int* x, int* feet);
void printer_unbuild(void);       // the sheet is gone
void printer_update(void);        // redraw what changed
