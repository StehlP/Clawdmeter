#pragma once
#include <stddef.h>
#include <stdint.h>

// Words in square pixels, for what Clawd holds up: 5x7 letters, each as wide
// as it is. Pure.
#define PIXEL_ROWS 7
#define PIXEL_LINES 2
#define PIXEL_LINE_STEP (PIXEL_ROWS + 2)

// A letter's columns from the left, bit 0 at the top; returns how many (0-5).
int pixel_glyph(char c, uint8_t out[5]);
int pixel_text_width(const char* s, size_t n);

struct PixelLines {
    const char* at[PIXEL_LINES];
    size_t      len[PIXEL_LINES];
    int         count, width;   // pixels of the widest
    bool        whole;          // false: words left out, or one wider than asked for
};
// `s` broken between words into lines of at most `width` pixels.
PixelLines pixel_wrap(const char* s, int width);
