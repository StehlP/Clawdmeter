#include "sessions_screen.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <mutex>
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "clawd_anim.h"
#include "clawd_director.h"
#include "clawd_policy.h"
#include "clawd_prefs.h"
#include "display_geometry.h"
#include "hal/board_caps.h"
#include "hal/console.h"
#include "pages.h"
#include "performer.h"
#include "pixel_text.h"
#include "sessions.h"
#include "signals.h"
#include "splash_geometry.h"
#include "theme.h"
#include "ui.h"

// ---- What the app said ----
static SessionList list = {};
static bool        heard = false;        // any frame since boot
static uint32_t    heard_ms = 0;
static std::mutex  inbox_lock;
static char        inbox[SES_FRAME_MAX + 1];
static bool        inbox_full = false;
#define HEARD_LASTS_MS 100000   // the app repeats itself every 30 s

// Without the computer nothing about the sessions is known.
static bool known(void) { return ble_get_state() == BLE_STATE_CONNECTED && millis() - heard_ms < HEARD_LASTS_MS; }
bool sessions_present(void) { return heard; }
bool sessions_busy(void) {
    return heard && known() && sessions_count(list, SES_DONE) < list.count;
}

void sessions_on_frame(const uint8_t* data, size_t n) {
    if (n < 2 || n - 1 > SES_FRAME_MAX) return;
    std::lock_guard<std::mutex> hold(inbox_lock);
    memcpy(inbox, data + 1, n - 1);
    inbox[n - 1] = '\0';
    inbox_full = true;
}

// ---- Measures ----
// The page is drawn on a grid of half squares, 240 across the shorter side
// of a 480 panel: `sq` is the side of one of the squares the desks and the
// ones at them are made of, two of the grid.
static int      W = 480, H = 480, sq = 4;
static bool     round_panel = false;
static lv_obj_t* stage = nullptr;

static int U(int v) { return (v * sq) >> 1; }
static int text_cell(void) { return sq > 2 ? sq : 2; }

static const uint32_t STATE_HEX[SES_STATE_COUNT] = { 0xf0b84a, 0xe0845f, 0x6aa9ff };
static const uint32_t LINK_HEX[SES_STATE_COUNT] = { 0x8a6a30, 0x7a4a40, 0x3a5a90 };
#define INK 0x14101f

// ---- Squares ----
struct Painter {
    lv_layer_t*        layer;
    lv_area_t          clip;
    lv_draw_rect_dsc_t d;
    uint32_t           hex;
};
static Painter* pen = nullptr;

static bool sees(int x0, int y0, int x1, int y1) {
    return x1 > pen->clip.x1 && x0 <= pen->clip.x2 && y1 > pen->clip.y1 && y0 <= pen->clip.y2;
}
// From x0, y0 up to but without x1, y1.
static void fill_color(int x0, int y0, int x1, int y1, lv_color_t c) {
    if (x1 <= x0 || y1 <= y0 || !sees(x0, y0, x1, y1)) return;
    pen->d.bg_color = c;
    const lv_area_t a = { x0, y0, x1 - 1, y1 - 1 };
    lv_draw_rect(pen->layer, &pen->d, &a);
}
static void fill(int x0, int y0, int x1, int y1, uint32_t hex) { fill_color(x0, y0, x1, y1, lv_color_hex(hex)); }
// A rectangle of the grid from a point on the screen.
static void box(int ox, int oy, int x, int y, int w, int h, uint32_t hex) {
    fill(ox + U(x), oy + U(y), ox + U(x + w), oy + U(y + h), hex);
}

static int disc_half(int q, int row) { return (int)sqrtf((float)(q * q - row * row) + q * .6f); }
static void disc(int cx, int cy, int q, uint32_t hex) {
    if (!sees(cx - U(q + 2), cy - U(q + 2), cx + U(q + 2), cy + U(q + 2))) return;
    for (int r = -q; r <= q; r++) {
        const int w = disc_half(q, r);
        box(cx, cy, -w, r, 2 * w + 1, 1, hex);
    }
}

// Capitals and digits, three by five; each hex digit is a row.
static const char* rows_of(char c) {
    static const char* const LETTERS[26] = {
        "75755", "65656", "74447", "65556", "74647", "74644", "74557", "55755", "72227", "11157", "55655", "44447",
        "57755", "65555", "75557", "75744", "75573", "65655", "74717", "72222", "55557", "55552", "55775", "55255",
        "55222", "71247" };
    static const char* const DIGITS[10] = { "75557", "26227", "71747", "71717", "55711",
                                            "74717", "74757", "71222", "75757", "75717" };
    if (c >= 'A' && c <= 'Z') return LETTERS[c - 'A'];
    if (c >= '0' && c <= '9') return DIGITS[c - '0'];
    return c == '-' ? "00700" : c == '_' ? "00007" : c == '.' ? "00002" : c == '+' ? "02720" : c == '%' ? "51245" : "00000";
}

static int  text_width(const char* s, int k) { return ((int)strlen(s) * 4 - 1) * k; }
// With a dark edge, to be read over whatever is behind.
static void text(const char* s, int x, int y, int k, uint32_t hex) {
    const int w = text_width(s, k), edge = k > 2 ? k / 2 : 1;
    if (!sees(x - edge, y - edge, x + w + edge, y + 5 * k + edge)) return;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; s[i]; i++) {
            const char* rows = rows_of(s[i]);
            for (int r = 0; r < 5; r++) {
                const int bits = rows[r] - '0';
                for (int b = 0; b < 3; b++) {
                    if (!(bits & (4 >> b))) continue;
                    int e = b;
                    while (e < 2 && bits & (4 >> (e + 1))) e++;
                    const int x0 = x + (i * 4 + b) * k, x1 = x + (i * 4 + e + 1) * k, y0 = y + r * k;
                    if (pass) fill(x0, y0, x1, y0 + k, hex);
                    else      fill(x0 - edge, y0 - edge, x1 + edge, y0 + k + edge, 0);
                    b = e;
                }
            }
        }
    }
}

// What of a row near the bottom is clear of the glass's round corners.
static void inside(int y, int* x0, int* x1) {
    panel_row_span(W, H, round_panel, y, x0, x1);
    if (round_panel) return;
    const int r = (W < H ? W : H) * 15 / 100, in = y - (H - r);
    if (in > 0) *x0 = in >= r ? r : r - (int)sqrtf((float)(r * r - in * in));
    *x1 = W - *x0;
}

// ---- Planets ----
static const uint32_t GROUND[SES_MAX] = { 0x4f7f9a, 0x8a5a7a, 0xdfeef2, 0xa08a6a, 0x5a4a8a, 0x3a6a9a, 0x6e6478, 0x8a7a4a };
static const uint32_t RELIEF[SES_MAX] = { 0x7fa860, 0xc98a9a, 0xa8ccd8, 0x806c50, 0x7a68b0, 0x6aa880, 0x544c5e, 0xb0a060 };
static const uint32_t COAT[SES_MAX]   = { 0x8fbf7a, 0xd98aa8, 0x8fd0dc, 0xe8dcc0, 0xa98fd8, 0x4fa898, 0xb8a8b8, 0xc0cc70 };
static const uint32_t SHADE[SES_MAX]  = { 0x6a9658, 0xb0688a, 0x68a8b6, 0xc0b08c, 0x806ab0, 0x36806f, 0x8f8090, 0x969f4c };

// Its surface is worked out once, a byte for each half square, as it takes
// a sine for every one: 0 = sky, else an index into its colours.
enum { G_SKY, G_GROUND, G_RELIEF, G_GROUND_DARK, G_RELIEF_DARK, G_RING };
#define RING 5   // how far a ring sticks out
struct Globe {
    uint8_t  look = 0, q = 0;
    uint8_t* map = nullptr;      // (2 (q + RING) + 1) x (2q + 1)
};
static Globe globe[SES_MAX];

static bool relief_at(int look, float a, float b) {
    auto crater = [&](float x, float y, float r2) { return (a - x) * (a - x) + (b - y) * (b - y) < r2; };
    switch (look) {
    case 0: case 5: return sinf(a * .7f + look) + cosf(b * .8f + a * .3f) > .55f;                  // land
    case 1:         return fabsf(fmodf(b + a * .25f + 20, 6)) < 2;                                  // bands
    case 2:         return b > 4 + sinf(a) * 1.5f || b < -5 + sinf(a * 1.3f);                       // ice caps
    case 3: case 6: return crater(-4, -2, 6) || crater(3, 3, 9) || crater(3, -5, 3);
    default:        return fmodf(b + sinf(a * .6f) * 1.5f + 20, 5) < 2;                             // waves
    }
}

static uint32_t dark(uint32_t c) {
    auto mix = [](uint32_t v, uint32_t to) { return (v * 62 + to * 38) / 100; };
    return mix(c >> 16 & 255, 8) << 16 | mix(c >> 8 & 255, 8) << 8 | mix(c & 255, 26);
}

static void globe_make(Globe* g, int look, int q) {
    if (g->map && g->look == look && g->q == q) return;
    heap_caps_free(g->map);
    const int wide = 2 * (q + RING) + 1, high = 2 * q + 1;
    g->map = (uint8_t*)heap_caps_malloc((size_t)wide * high, MALLOC_CAP_SPIRAM);
    if (!g->map) g->map = (uint8_t*)heap_caps_malloc((size_t)wide * high, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    g->look = (uint8_t)look;
    g->q = (uint8_t)q;
    if (!g->map) return;             // a plain one is drawn
    memset(g->map, G_SKY, (size_t)wide * high);
    for (int v = -q; v <= q; v++) {
        const int w = disc_half(q, v);
        for (int u = -w; u <= w; u++) {
            const bool relief = relief_at(look, u * 9.f / q, v * 9.f / q), shaded = (u + v) * .7f > q * .62f;
            g->map[(v + q) * wide + u + q + RING] =
                (uint8_t)(relief ? (shaded ? G_RELIEF_DARK : G_RELIEF) : (shaded ? G_GROUND_DARK : G_GROUND));
        }
    }
    if (look != 1 && look != 4) return;
    for (int u = -q - RING; u <= q + RING; u++) {
        const float v = u * .22f;
        if (!(abs(u) > q - 2 || v > 0 || u > -q * .4f)) continue;   // behind it
        for (int r = 0; r < 2; r++) {
            const int row = (int)lroundf(v) + 1 + r;
            if (row >= -q && row <= q) g->map[(row + q) * wide + u + q + RING] = G_RING;
        }
    }
}

static void globe_draw(const Globe& g, int cx, int cy) {
    const int q = g.q;
    if (!sees(cx - U(q + RING + 1), cy - U(q + 1), cx + U(q + RING + 2), cy + U(q + 2))) return;
    if (!g.map) { disc(cx, cy, q, GROUND[g.look]); return; }
    const uint32_t color[] = { 0, GROUND[g.look], RELIEF[g.look], dark(GROUND[g.look]), dark(RELIEF[g.look]), COAT[g.look] };
    const int wide = 2 * (q + RING) + 1;
    for (int r = 0; r < 2 * q + 1; r++) {
        const uint8_t* row = g.map + r * wide;
        for (int u = 0; u < wide;) {
            int e = u + 1;
            while (e < wide && row[e] == row[u]) e++;
            if (row[u]) box(cx, cy, u - q - RING, r - q, e - u, 1, color[row[u]]);
            u = e;
        }
    }
}

// ---- The ones at the desks ----
// Twelve squares by ten, each its own shape; `t` counts up every 300 ms.
static void worker(int ox, int oy, int look, int state, uint32_t t, bool cheer) {
    if (state == SES_WAITING && t % 2) oy -= sq;
    const uint32_t a = COAT[look], b = SHADE[look];
    auto s = [&](int x, int y, int w, int h, uint32_t c) { fill(ox + x * sq, oy + y * sq, ox + (x + w) * sq, oy + (y + h) * sq, c); };
    switch (look) {
    case 0: s(2, 3, 8, 5, a); s(3, 2, 6, 1, a); s(5, 0, 1, 2, b); s(5, -1, 2, 1, 0xf6ecd8); break;               // a sprout
    case 1: s(2, 3, 8, 5, a); s(2, 1, 2, 2, a); s(8, 1, 2, 2, a); break;                                         // ears
    case 2: s(3, 0, 6, 8, a); break;                                                                             // tall
    case 3: s(2, 1, 8, 7, 0x54688a); s(1, 2, 10, 5, 0x54688a); s(3, 3, 6, 5, a); s(2, 2, 2, 1, 0xffffff); break; // a helmet
    case 4: s(1, 3, 10, 5, a); s(2, 2, 8, 1, a); break;                                                          // wide, a visor
    case 5: s(2, 3, 8, 5, a); s(3, 1, 1, 2, b); s(8, 1, 1, 2, b); s(2, 0, 2, 1, a); s(8, 0, 2, 1, a); break;     // stalks
    case 6: s(2, 3, 8, 5, a); s(1, 2, 10, 1, b); s(3, 0, 6, 2, b); break;                                        // a hat
    default: s(5, 1, 2, 1, a); s(4, 2, 4, 1, a); s(3, 3, 6, 1, a); s(2, 4, 8, 4, a); break;                      // a drop
    }
    const bool slim = look == 2 || look == 3;
    s(slim ? 3 : 2, 7, slim ? 6 : 8, 1, b);
    s(3, 8, 2, 2, a);
    s(7, 8, 2, 2, a);
    if (state == SES_WAITING || cheer) {                           // both arms up
        s(0, 2, 1, 3, a); s(11, 2, 1, 3, a); s(1, 4, 1, 1, a); s(10, 4, 1, 1, a);
    } else {                                                       // typing, or at rest
        const bool up = state == SES_WORKING && (t + look) % 2;
        s(0, up ? 4 : 5, 2, 2, a);
        s(10, up || state == SES_DONE ? 5 : 4, 2, 2, a);
    }
    if (look == 4) {
        s(2, 4, 8, 2, INK);
        if (state != SES_DONE) s(3 + (int)(t / 2 % 4), 4, 2, 2, STATE_HEX[state]);
        else                   s(3, 5, 6, 1, STATE_HEX[state]);
    } else if (state == SES_DONE) {
        s(3, 5, 2, 1, INK); s(7, 5, 2, 1, INK);
    } else {
        s(4, 4, 1, 2, INK); s(7, 4, 1, 2, INK);
    }
}

static void desk(int x, int y, int look, int state, uint32_t t, bool cheer) {
    worker(x - U(12), y - U(20), look, state, t, cheer);
    box(x, y, -12, -5, 24, 2, 0xd9a06a);
    box(x, y, -12, -3, 24, 2, 0x8f5a32);
    box(x, y, -11, -1, 2, 4, 0x6e4530);
    box(x, y, 9, -1, 2, 4, 0x6e4530);
    box(x, y, -5, -10, 11, 5, INK);
    box(x, y, -4, -9, 9, 4, 0x8f9cc0);
    box(x, y, -1, -8, 3, 2, STATE_HEX[state]);
}

// ---- A tap taken ----
// The planet swells and settles, its name and its link light up, and a light
// runs down the link to Clawd, who starts as it gets there.
#define POP_MS     900
#define POP_SWELL  6                  // the most it grows, in half squares
#define SIGNAL_AT  80                 // the light sets off
#define SIGNAL_MS  600                // and takes this long
static uint8_t  pop_id = 0;
static uint32_t pop_at = 0;
static int      pop_ms = -1;          // how far along, -1 = none
static bool     signal_due = false;   // the light has yet to reach him

static bool popping(uint8_t id) { return pop_ms >= 0 && id == pop_id; }
static int pop_swell(void) {
    const float up = pop_ms < 60 ? pop_ms / 60.f : 1;
    const int s = (int)lroundf(8 * up * expf(-pop_ms / 230.f) * cosf(pop_ms / 85.f));
    return s > POP_SWELL ? POP_SWELL : s;
}

static void ring(int cx, int cy, int r, int thick, uint32_t hex) {
    for (int v = -r; v <= r; v++) {
        const int w = disc_half(r, v), in = abs(v) < r - thick ? disc_half(r - thick, v) : -1;
        if (in < 0) { box(cx, cy, -w, v, 2 * w + 1, 1, hex); continue; }
        box(cx, cy, -w, v, w - in, 1, hex);
        box(cx, cy, in + 1, v, w - in, 1, hex);
    }
}

static void icon(int x, int y, int state, uint32_t t) {
    if (state == SES_WAITING && t % 4 < 3) {
        box(x, y, -1, -1, 6, 14, INK);
        box(x, y, 0, 0, 4, 7, STATE_HEX[state]);
        box(x, y, 0, 9, 4, 3, STATE_HEX[state]);
    } else if (state == SES_DONE) {
        static const uint8_t DOWN[9] = { 4, 5, 6, 7, 6, 5, 4, 3, 2 };
        for (int i = 0; i < 9; i++) box(x, y, i - 1, DOWN[i], 1, 3, STATE_HEX[state]);
    }
}

// ---- The picture ----
// What the tick decided, so every band of one refresh draws the same.
struct Spot { int x, y, q; char label[SES_NAME + 6]; };
static Sky      sky;
static Spot     spot[SES_MAX];
static uint8_t  by_height[SES_MAX];    // the far ones first
static uint32_t drawn_ms = 0;          // the planets' clock
static uint32_t moon_ms = 0;
static bool     offline = false;
static int      mid_x = 240, mid_y = 236;

struct Actor {
    const ClawdAnim* anim;
    uint16_t frame;
    int      x, feet;      // the middle of the stage, his floor
    int      cell;
    bool     mirror, on_platform, shown;
};
static Actor clawd = {};
static char  sign[80] = "";

static void draw_actor(const Actor& c) {
    const ClawdAnim* a = c.anim;
    if (!a || !c.shown) return;
    const uint8_t* src = clawd_frame(a, c.frame);
    for (int r = 0; r < a->h; r++) {
        const int y = c.feet + (a->oy - CLAWD_ART_H + r) * c.cell;
        if (!sees(-W, y, 2 * W, y + c.cell)) continue;
        for (int i = 0; i < a->w;) {
            const uint8_t v = src[r * a->w + i];
            int e = i + 1;
            while (e < a->w && src[r * a->w + e] == v) e++;
            if (v && v < CLAWD_PALETTE_SIZE) {
                const int u0 = a->ox - 27 + i, u1 = a->ox - 27 + e;
                const uint16_t p = a->palette[v];
                fill_color(c.x + (c.mirror ? -u1 : u0) * c.cell, y, c.x + (c.mirror ? -u0 : u1) * c.cell, y + c.cell,
                           lv_color_make((uint8_t)((p >> 11) * 255 / 31), (uint8_t)((p >> 5 & 63) * 255 / 63),
                                         (uint8_t)((p & 31) * 255 / 31)));
            }
            i = e;
        }
    }
}

// The words of an alert or a greeting, on his raised hands.
#define SIGN_POSE "pointing"
#define SIGN_UP   4
static void sign_box(lv_area_t* out, PixelLines* lines, int* px) {
    *px = sq > 2 ? sq / 2 : 1;
    const int across = W * (round_panel ? 5 : 6) / 10 / *px;
    *lines = pixel_wrap(sign, across < 80 ? across : 80);
    const int w = (lines->width + 8) * *px, h = (PIXEL_ROWS + (lines->count - 1) * PIXEL_LINE_STEP + 8) * *px;
    const ClawdAnim* a = clawd_anim(SIGN_POSE);
    const int hands = clawd.feet - (a ? CLAWD_ART_H - a->oy : 20) * clawd.cell;
    int y = hands - h + 2 * clawd.cell;
    if (y < sq) y = sq;
    *out = { clawd.x - w / 2, y, clawd.x - w / 2 + w - 1, y + h - 1 };
}

static void draw_sign(void) {
    lv_area_t b;
    PixelLines lines;
    int px;
    sign_box(&b, &lines, &px);
    if (!sees(b.x1, b.y1, b.x2 + 1, b.y2 + 1)) return;
    fill(b.x1, b.y1, b.x2 + 1, b.y2 + 1, 0x8f8a80);
    fill(b.x1 + px, b.y1 + px, b.x2 + 1 - px, b.y2 + 1 - px, 0xfaf9f5);
    int y = b.y1 + 4 * px;
    for (int n = 0; n < lines.count; n++, y += PIXEL_LINE_STEP * px) {
        int x = clawd.x - pixel_text_width(lines.at[n], lines.len[n]) * px / 2;
        for (size_t i = 0; i < lines.len[n]; i++) {
            uint8_t g[5];
            const char c = lines.at[n][i];
            const int w = c == ' ' ? 0 : pixel_glyph(c, g);
            for (int col = 0; col < w; col++)
                for (int r = 0; r < PIXEL_ROWS; r++)
                    if (g[col] & (1 << r)) fill(x + col * px, y + r * px, x + (col + 1) * px, y + (r + 1) * px, INK);
            x += (c == ' ' ? 3 : w + 1) * px;
        }
    }
}

static void draw_moons(bool front) {
    static const struct { int8_t r; float speed; uint32_t hex; uint8_t q; } MOONS[3] = {
        { 30, .13f, 0xc4cce0, 2 }, { 34, -.09f, 0xc98a9a, 2 }, { 27, .2f, 0x8f9cc0, 1 } };
    for (int i = 0; i < 3; i++) {
        const float a = fmodf(moon_ms / 300.f * MOONS[i].speed, 6.2831853f) + i * 2.1f, z = sinf(a);
        if ((z > 0) != front) continue;
        disc(mid_x + U((int)lroundf(cosf(a) * MOONS[i].r)), mid_y + U((int)lroundf(z * MOONS[i].r * .45f) + 2),
             MOONS[i].q, MOONS[i].hex);
    }
}

static void draw_link(const Spot& p, int state, int i) {
    const int dx = p.x - mid_x, dy = p.y - mid_y, k = U(1) ? U(1) : 1;
    const bool pop = popping(list.s[i].id);
    const int edge = pop ? 4 * k : 2 * k;
    if (!sees((dx < 0 ? p.x : mid_x) - edge, (dy < 0 ? p.y : mid_y) - edge, (dx < 0 ? mid_x : p.x) + edge,
              (dy < 0 ? mid_y : p.y) + edge)) return;
    // Steps of one half square along the longer way, a run at a time.
    const int steps = (abs(dx) > abs(dy) ? abs(dx) : abs(dy)) / k;
    for (int s = 0; s <= steps; s++) {
        const int x = mid_x + (steps ? dx * s / steps : 0), y = mid_y + (steps ? dy * s / steps : 0);
        if (pop) fill(x, y, x + 2 * k, y + 2 * k, STATE_HEX[state]);
        else     fill(x, y, x + k, y + k, LINK_HEX[state]);
    }
    if (pop) {
        // The light, from the planet to him, with a tail.
        for (int e = 3; e >= 0; e--) {
            const float u = (float)(pop_ms - SIGNAL_AT - e * 35) / SIGNAL_MS;
            if (u <= 0 || u >= 1) continue;
            const int x = p.x - (int)(dx * u), y = p.y - (int)(dy * u), r = (4 - e) * k;
            fill(x - r, y - r, x + r, y + r, e ? STATE_HEX[state] : 0xffffff);
        }
        return;
    }
    if (state != SES_WORKING) return;
    for (int e = 0; e < 2; e++) {
        const float h = fmodf((drawn_ms / 300.f + i * 3) / 14 + e * .5f, 1);
        const int x = mid_x + (int)(dx * h), y = mid_y + (int)(dy * h);
        fill(x - k, y - k, x + 2 * k, y + 2 * k, 0xffffff);
    }
}

// The stars, on the 240 grid: scattered by chance, then picked for hardly any
// three in an even row, which the eye finds at once.
static const uint8_t STARS[][2] = {
    { 121, 159 }, { 98, 71 }, { 38, 50 }, { 224, 176 }, { 4, 89 }, { 131, 121 }, { 232, 157 }, { 23, 88 },
    { 144, 160 }, { 182, 13 }, { 189, 100 }, { 46, 183 }, { 118, 188 }, { 111, 43 }, { 46, 63 }, { 16, 31 },
    { 36, 132 }, { 19, 201 }, { 179, 101 }, { 205, 194 }, { 230, 29 }, { 77, 55 }, { 175, 60 }, { 188, 206 },
    { 110, 230 }, { 71, 236 }, { 56, 104 }, { 74, 90 }, { 210, 14 }, { 229, 4 }, { 228, 108 }, { 17, 232 },
    { 99, 219 }, { 128, 38 }, { 9, 63 }, { 235, 220 }, { 31, 155 }, { 3, 34 }, { 198, 151 }, { 53, 232 },
    { 221, 54 }, { 87, 5 }, { 7, 131 }, { 130, 140 }, { 20, 104 }, { 52, 166 },
};
#define STAR_COUNT ((int)(sizeof(STARS) / sizeof(STARS[0])))

// How much is used, small and grey in the bottom corners: the session's on the
// left, the week's on the right. Only what is known now: none of it is drawn
// while the meters themselves are old.
#define USAGE_HEX      0x6a7096
#define USAGE_HIGH_HEX 0xc8605a       // from 80 %, where the meters turn red
static UsageData used = {};
static int       used_show = 0;       // SESSIONS_USAGE_*, 0 = nothing to show

void sessions_usage(const UsageData& u) {
    if (!u.ok) return;
    used = u;
    if (used_show && stage) lv_obj_invalidate(stage);
}

static void draw_usage(void) {
    if (!used_show) return;
    const int k = text_cell() * 3 / 4 > 2 ? text_cell() * 3 / 4 : 2, y = H - 5 * k - U(round_panel ? 14 : 6);   // in the round, over the "+2"
    const int kind = usage_meter_kind(&used);
    int x0, x1;
    inside(y + 5 * k, &x0, &x1);
    for (int week = 0; week < 2; week++) {
        if (!(used_show & (week ? SESSIONS_USAGE_WEEK : SESSIONS_USAGE_5H))) continue;
        const int pct = (int)lroundf(week && kind != 2 ? used.weekly_pct : used.session_pct);
        char s[12];
        snprintf(s, sizeof(s), "%s %d%%", kind == 2 ? "MO" : week ? "7D" : "5H", pct);
        const int w = text_width(s, k);
        // A round panel has no corners: either side of the middle.
        const int x = round_panel ? (week ? W / 2 + U(10) : W / 2 - U(10) - w) : week ? x1 - U(4) - w : x0 + U(4);
        text(s, x, y, k, pct >= 80 ? USAGE_HIGH_HEX : USAGE_HEX);
    }
}

// Which of them there are for this account: no 5-hour limit, or only a spend.
static int usage_wanted(void) {
    const int want = screens_get() & (SESSIONS_USAGE_5H | SESSIONS_USAGE_WEEK);
    if (!want || offline || !used.valid || !ui_meters_live()) return 0;
    const int kind = usage_meter_kind(&used);
    return kind == 2 ? SESSIONS_USAGE_5H : kind == 1 ? SESSIONS_USAGE_WEEK : want;
}

static void draw(lv_event_t* e) {
    static Painter p;
    p.layer = lv_event_get_layer(e);
    p.clip = p.layer->_clip_area;
    lv_draw_rect_dsc_init(&p.d);
    p.d.bg_opa = LV_OPA_COVER;
    pen = &p;
    const uint32_t t = drawn_ms / 300;

    // Each star twinkles once in 24 s, at a moment drawn afresh each time: no
    // two keep doing it together.
    for (int i = 0; i < STAR_COUNT; i++) {
        const uint32_t at = t + i * 37;
        uint32_t h = (at / 80 * 46 + i) * 2654435761u;
        h = (h ^ h >> 15) * 2246822519u;
        const uint32_t beat = at % 80 - (h ^ h >> 13) % 77;   // huge before its turn
        const int x = STARS[i][0] * W / 240, y = STARS[i][1] * H / 240, k = U(1) ? U(1) : 1;
        fill(x, y, x + k, y + k, beat == 1 || beat == 2 ? 0xf6ecd8 : beat == 0 || beat == 3 ? 0x8f8fa0 : i % 4 == 0 ? 0x5a6390 : 0x3d4466);
    }
    const int n = offline ? 0 : list.count;
    if (n == 0) {
        const char* word = offline ? "OFFLINE" : "IDLE";
        const int k = text_cell() * 3 / 2;
        draw_actor(clawd);
        if (sign[0] && clawd.on_platform) draw_sign();
        text(word, (W - text_width(word, k)) / 2, mid_y + U(68), k, 0x8f95b8);
        draw_usage();
        return;
    }
    for (int i = 0; i < n; i++) draw_link(spot[i], list.s[i].state, i);
    draw_moons(false);
    box(mid_x, mid_y, -15, 10, 30, 2, 0x8f9cc0);
    box(mid_x, mid_y, -13, 12, 26, 3, 0x59659a);
    box(mid_x, mid_y, -9, 15, 18, 2, 0x343f66);
    if (clawd.on_platform) draw_actor(clawd);
    draw_moons(true);
    for (int j = 0; j < n; j++) {
        const int i = by_height[j], look = list.s[i].look, state = list.s[i].state;
        const Spot& s = spot[i];
        const bool pop = popping(list.s[i].id);
        const int grown = pop ? POP_SWELL + 4 : 0, q = globe[i].q;
        if (!sees(s.x - U(36), s.y - U(s.q + 24 + grown), s.x + U(36), s.y + U(s.q + 4 + grown))) continue;
        if (pop && pop_ms < 160) ring(s.x, s.y, q + 3, 2, 0xffffff);
        if (state == SES_WAITING && t % 2) disc(s.x, s.y, q + 2, STATE_HEX[state]);
        globe_draw(globe[i], s.x, s.y);
        desk(s.x, s.y - U(q - 1), look, state, t, pop);
        icon(s.x + U(s.x > W * 13 / 16 ? -20 : 14), s.y - U(q + 18), state, t);
    }
    const int k = text_cell();
    for (int i = 0; i < n; i++) {
        const Spot& s = spot[i];
        if (!s.label[0]) continue;
        const int y = s.y + U(s.q + 2), w = text_width(s.label, k);
        // Clear of the glass's round corners.
        int x0, x1;
        inside(y + 5 * k, &x0, &x1);
        int x = s.x - w / 2;
        if (x > x1 - w - U(5)) x = x1 - w - U(5);
        if (x < x0 + U(5)) x = x0 + U(5);
        text(s.label, x, y, k, popping(list.s[i].id) ? 0xffffff : STATE_HEX[list.s[i].state]);
    }
    if (list.more) {
        char more[8];
        snprintf(more, sizeof(more), "+%d", list.more);
        // Above the usage where there is no room between its two figures.
        const int up = used_show && !round_panel && W < 200 ? 6 * k + U(4) : 0;
        text(more, (W - text_width(more, k)) / 2, H - 5 * k - U(3) - up, k, 0x8f95b8);
    }
    draw_usage();
    if (!clawd.on_platform) draw_actor(clawd);
    else if (sign[0] && clawd.shown) draw_sign();
}

// ---- Clawd's comings and goings ----
enum Stay : uint8_t { AT_HOME, STARTLED, LEAVING, GONE, LURKING, COMING };
static Stay     stay = GONE;
static uint32_t stay_ms = 0, walk_ms = 1500;
static float    out = 1;              // how far off his platform, 1 = past the edge
static float    out_from = 1;
static int8_t   side = -1;            // which edge
static bool     trip = false;         // off on his own: a peek from the edge, then back
static bool     big = false;          // no planets: he is twice the size
static uint32_t frame_ms = 0;
static uint16_t speed = 100;
static const ClawdAnim* act = nullptr;
static bool     once = false;         // a single act, then what he was at
static bool     letting_go = false;   // the act's loop is over: its ending, then the next
static const char* news_act = nullptr;
static uint32_t slot = 0, slot_ms = 0, extra_ms = 60000;
static uint32_t sign_ms = 0;
static ClawdRng rng;
static int      tap_x = -1;

struct Work { uint8_t id; uint32_t since; };
static Work work[SES_MAX] = {};
#define LONG_WORK_MS (5 * 60 * 1000)

static int home_cell(void) { return (3 * sq + 2) / 4 * (big ? 2 : 1); }
static int home_feet(void) { return mid_y + U(big ? 36 : 10); }

static void invalidate_clawd(void) {
    const int c = clawd.cell ? clawd.cell : home_cell();
    lv_area_t a = { clawd.x - 28 * c, clawd.feet - CLAWD_ART_H * c, clawd.x + 28 * c, clawd.feet + 2 * c };
    lv_obj_invalidate_area(stage, &a);
}

static void invalidate_planet(const Spot& s) {
    const int wide = text_width(s.label, text_cell()) / 2 + U(7), across = U(36) > wide ? U(36) : wide;
    lv_area_t a = { s.x - across, s.y - U(s.q + 34), s.x + across, s.y + U(s.q + 14) };
    lv_obj_invalidate_area(stage, &a);
    // And the link, for the light on it.
    const int k = U(4) + 2;
    lv_area_t l = { (s.x < mid_x ? s.x : mid_x) - k, (s.y < mid_y ? s.y : mid_y) - k,
                    (s.x < mid_x ? mid_x : s.x) + k, (s.y < mid_y ? mid_y : s.y) + k };
    lv_obj_invalidate_area(stage, &l);
}

static void start(const char* name, bool single, uint32_t now) {
    act = name ? clawd_anim(name) : nullptr;
    clawd.anim = act ? act : clawd_anim("walking");     // its first frame is him standing
    clawd.frame = 0;
    once = single && act;
    letting_go = false;
    speed = 100;
    frame_ms = now;
}

// The next frame when it is due; true when the act has ended.
static bool step(uint32_t now) {
    if (!act || now - frame_ms < clawd_hold(clawd.anim, clawd.frame, speed)) return false;
    frame_ms = now;
    uint16_t next = clawd.frame + 1;
    if (!once && !letting_go && clawd.frame == act->loop_end) next = act->loop_start;
    if (next >= act->frame_count) {
        if (once || letting_go) return true;
        next = act->loop_start;
    }
    clawd.frame = next;
    return false;
}

static void walk(bool away, uint32_t ms, uint32_t now) {
    stay = away ? LEAVING : COMING;
    stay_ms = now;
    walk_ms = ms;
    out_from = out;
    start(!away && clawd_rng_chance(&rng, 25) ? "crab walking" : "walking", false, now);
    clawd.frame = act->loop_start;
    speed = ms < 1000 ? 250 : 150;
    clawd.mirror = (side < 0) == away;
}

static void place(void) {
    clawd.cell = home_cell();
    const int far = W / 2 + 14 * clawd.cell;
    // Whole squares of his, or he shimmers.
    clawd.x = mid_x + side * ((int)(out * far) / clawd.cell * clawd.cell);
    clawd.feet = home_feet();
    clawd.on_platform = stay == AT_HOME || stay == STARTLED;
    clawd.shown = stay != GONE;
    if (stay == LURKING) {                              // from the left edge, as it is drawn
        clawd.cell = (5 * sq + 2) / 4;
        int x0, x1;
        clawd.feet = mid_y + U(52);
        panel_row_span(W, H, round_panel, clawd.feet - 12 * clawd.cell, &x0, &x1);
        clawd.x = x0 + 27 * clawd.cell;
        clawd.mirror = false;
    }
}

static bool worked_long(uint8_t id, uint32_t now) {
    for (const Work& w : work) if (w.id == id) return now - w.since >= LONG_WORK_MS;
    return false;
}

static void at_home(uint32_t now, bool waiting) {
    const bool lively = clawd_tuning().idle_acts;
    if (now - slot_ms > 25000) { slot_ms = now; slot++; }
    if (sign[0]) {                                      // he holds it up, still
        const ClawdAnim* pose = clawd_anim(SIGN_POSE);
        if (act != pose || clawd.frame != SIGN_UP) { start(SIGN_POSE, false, now); clawd.frame = SIGN_UP; }
        frame_ms = now;
        clawd.mirror = false;
        return;
    }
    const char* want = offline ? nullptr : sessions_act(list, signals_activity() >= 3, lively, slot);
    if (waiting) {
        // Toward the one that waits, and nothing else while it does.
        for (int i = 0; i < list.count; i++)
            if (list.s[i].state == SES_WAITING) { clawd.mirror = spot[i].x < mid_x; break; }
        news_act = nullptr;
        if (!act || strcmp(act->name, "pointing") != 0 || once) start("pointing", false, now);
        step(now);
        return;
    }
    clawd.mirror = false;
    if (news_act && !once) {
        start(news_act, true, now);
        if (strcmp(news_act, "jumping") == 0) { clawd.frame = 1; speed = 160; }   // startled: at once
        news_act = nullptr;
        return;
    }
    const bool ended = step(now);
    const bool same = act ? want && strcmp(act->name, want) == 0 : !want;
    if (once ? ended : !same && (!act || ended)) { start(want, false, now); return; }
    if (once || !same) { letting_go = !once; return; }
    if (lively && now > extra_ms) {
        extra_ms = now + clawd_rng_range(&rng, 60000, 130000);
        if (list.count && clawd_rng_chance(&rng, 50)) news_act = "magnifier";
        else {
            trip = true;
            side = -1;
            walk(true, 1500, now);
        }
    }
}

// Where he is now. True when he has to be drawn again.
static bool move_clawd(uint32_t now) {
    const Actor was = clawd;
    const bool waiting = !offline && sessions_count(list, SES_WAITING) > 0;
    const bool taken = director_takes_clawd();
    const bool want_big = offline || list.count == 0;
    const char* say = ui_alert_shown() ? ui_alert_message() : director_greeting();
    static char said[sizeof(sign)] = "";
    if (!say) say = "";
    if (strncmp(said, say, sizeof(said) - 1) != 0) {    // up for a while, then the planets say it
        snprintf(said, sizeof(said), "%s", say);
        sign_ms = now;
    }
    const bool hold = said[0] && now - sign_ms < 8000;
    if (hold != (sign[0] != 0)) {
        snprintf(sign, sizeof(sign), "%s", hold ? said : "");
        lv_obj_invalidate(stage);
    }
    if (waiting || sign[0] || taken) trip = false;

    switch (stay) {
    case AT_HOME:
        if (taken || big != want_big) {
            if (director_peeking()) {                   // a tap: he starts, then is off
                side = tap_x < mid_x ? -1 : 1;
                stay = STARTLED;
                stay_ms = now;
                start("jumping", true, now);
                clawd.frame = 1;
                speed = 160;
            } else {
                side = -1;
                walk(true, 1300, now);
            }
            break;
        }
        at_home(now, waiting);
        break;
    case STARTLED:
        if (step(now) || now - stay_ms > 560) walk(true, 740, now);
        break;
    case LEAVING: {
        const float u = (float)(now - stay_ms) / walk_ms;
        out = out_from + u;
        step(now);
        if (out >= 1) {
            out = 1;
            stay = GONE;
            stay_ms = now;
            if (trip) {
                stay = LURKING;
                start("lurking", true, now);
            }
        } else if (!taken && !trip && big == want_big) {
            walk(false, 1160, now);                     // never mind: back he goes
        }
        break;
    }
    case LURKING:
        if (!trip) speed = 500;
        if (step(now)) { stay = GONE; stay_ms = now; trip = false; }
        break;
    case GONE:
        big = want_big;
        if (!taken) walk(false, 1160, now);
        break;
    case COMING:
        out = out_from - (float)(now - stay_ms) / walk_ms;
        step(now);
        if (taken) { walk(true, 740, now); break; }
        if (out <= 0) {
            out = 0;
            stay = AT_HOME;
            start(nullptr, false, now);
        }
        break;
    }
    if (stay != AT_HOME && stay != STARTLED && out < 0) out = 0;
    place();
    return memcmp(&was, &clawd, sizeof(clawd)) != 0;
}

bool sessions_clawd_gone(void) { return !stage || stay == GONE; }

// ---- The planets' places ----
static void pose(uint32_t now) {
    drawn_ms = now;
    const int n = list.count;
    // A turn every four minutes.
    const float turn = (float)(now % 235619u) / 235619.f * 6.2831853f - .6f;
    const int base = n < 2 ? 18 : n < 4 ? 15 : n < 6 ? 14 : n < 7 ? 12 : 11, tall = n > 5 ? 78 : 74;
    static const uint8_t LESS[SES_MAX] = { 0, 1, 2, 0, 2, 1, 0, 1 };
    for (int i = 0; i < n; i++) {
        const Planet& p = sky.p[i];
        const float a = p.angle + turn;
        Spot& s = spot[i];
        s.x = mid_x + (int)lroundf(cosf(a) * (54 + 40 * p.far) * W / 240);
        s.y = mid_y + (int)lroundf(sinf(a) * (48 + (tall - 48) * p.far) * H / 240);
        s.q = base - LESS[list.s[i].look];
        sessions_label(list.s[i], n, s.label, sizeof(s.label));
        globe_make(&globe[i], list.s[i].look, s.q + (popping(list.s[i].id) ? pop_swell() : 0));
        int k = i;
        for (; k > 0 && spot[by_height[k - 1]].y > s.y; k--) by_height[k] = by_height[k - 1];
        by_height[k] = (uint8_t)i;
    }
}

static void take_frame(uint32_t now, bool shown) {
    static char json[SES_FRAME_MAX + 1];
    {
        std::lock_guard<std::mutex> hold(inbox_lock);
        if (!inbox_full) return;
        memcpy(json, inbox, sizeof(json));
        inbox_full = false;
    }
    SessionList next;
    if (!sessions_parse(json, &next)) return;
    const bool first = !heard || offline;
    heard = true;
    heard_ms = now;
    uint8_t id = 0;
    const SesNews news = first ? SES_NO_NEWS : sessions_news(list, next, &id);
    if (shown && clawd_tuning().reactions) {
        if (news == SES_FINISHED) news_act = worked_long(id, now) ? "trumpet" : "jumping happy";
        else if (news == SES_OPENED && !news_act) news_act = "waving";
    }
    // Since when each has been at it.
    Work was[SES_MAX];
    memcpy(was, work, sizeof(was));
    for (int i = 0; i < SES_MAX; i++) {
        work[i] = Work{ 0, now };
        if (i >= next.count) continue;
        work[i].id = next.s[i].id;
        if (next.s[i].state == SES_DONE) continue;
        for (const Work& w : was) if (w.id == work[i].id) work[i].since = w.since;
    }
    bool same = next.count == list.count;
    for (int i = 0; same && i < next.count; i++) same = next.s[i].id == list.s[i].id;
    list = next;
    if (!same || sky.count != next.count)
        sky_follow(&sky, list, next.count == SES_MAX ? SES_CLEAREST : (uint8_t)clawd_rng_range(&rng, 0, SES_LAYOUTS - 1));
    if (stage) { pose(now); lv_obj_invalidate(stage); }
}

// ---- The page ----
void sessions_build(lv_obj_t* sheet) {
    const DisplayGeometry g = display_geometry();
    W = g.width;
    H = g.height;
    round_panel = board_caps().round_panel;
    sq = (W < H ? W : H) / 116;
    if (sq < 1) sq = 1;
    mid_x = W / 2;
    mid_y = H * 118 / 240;
    lv_obj_set_style_bg_color(sheet, lv_color_black(), 0);
    stage = lv_obj_create(sheet);
    lv_obj_remove_style_all(stage);
    lv_obj_remove_flag(stage, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(stage, W, H);
    lv_obj_add_event_cb(stage, draw, LV_EVENT_DRAW_MAIN, nullptr);
    const uint32_t now = millis();
    static bool seeded = false;
    if (!seeded) { clawd_rng_seed(&rng, now ^ 0x5E55u); seeded = true; }
    offline = !known();
    big = offline || list.count == 0;
    stay = GONE;                       // he walks in
    out = 1;
    side = clawd_rng_chance(&rng, 50) ? 1 : -1;
    trip = false;
    pop_ms = -1;
    news_act = nullptr;
    extra_ms = now + clawd_rng_range(&rng, 60000, 130000);
    slot_ms = now;
    pose(now);
    moon_ms = now;
    place();
}

void sessions_unbuild(void) {
    stage = nullptr;
    for (Globe& g : globe) {
        heap_caps_free(g.map);
        g = Globe{};
    }
}

void sessions_tick(bool shown) {
    const uint32_t now = millis();
    take_frame(now, shown);
    if (!shown || !stage) return;
    if (offline != !known()) {
        offline = !offline;
        lv_obj_invalidate(stage);
    }
    const int wanted = usage_wanted();
    if (wanted != used_show) { used_show = wanted; lv_obj_invalidate(stage); }
    static uint32_t pop_drawn = 0;
    if (pop_ms >= 0 && now - pop_drawn >= 40) {
        pop_drawn = now;
        pop_ms = now - pop_at < POP_MS ? (int)(now - pop_at) : -1;
        for (int i = 0; i < list.count; i++) {
            if (list.s[i].id != pop_id) continue;
            globe_make(&globe[i], list.s[i].look, spot[i].q + (pop_ms < 0 ? 0 : pop_swell()));
            invalidate_planet(spot[i]);
        }
        if (signal_due && now - pop_at >= SIGNAL_AT + SIGNAL_MS) {
            signal_due = false;
            if (stay == AT_HOME && clawd_tuning().reactions) news_act = "jumping";
        }
    }
    // Boards without PSRAM draw it less often.
    static uint32_t glide_ms = 0;
    const uint32_t every = performer_available() ? 200 : 400;
    if (now - drawn_ms >= every) {
        sky_glide(&sky, now - glide_ms > 1000 ? every : now - glide_ms);
        glide_ms = now;
        pose(now);
        moon_ms = now;
        lv_obj_invalidate(stage);
    }
    const Actor was = clawd;
    if (move_clawd(now)) {
        const Actor is = clawd;
        clawd = was;
        invalidate_clawd();
        clawd = is;
        invalidate_clawd();
    }
}

bool sessions_tap(int x, int y) {
    tap_x = x;
    if (offline) return false;
    int best = -1;
    int32_t near = 0;
    const int reach = U(24) > 22 ? U(24) : 22;
    for (int i = 0; i < list.count; i++) {
        const int32_t dx = spot[i].x - x, dy = spot[i].y - U(8) - y, d = dx * dx + dy * dy;
        if (d > reach * reach || (best >= 0 && d >= near)) continue;
        best = i;
        near = d;
    }
    if (best < 0) return false;
    device_console().printf("sessions: planet %d tapped\n", list.s[best].id);
    ble_send_open(list.s[best].id);
    pop_id = list.s[best].id;
    pop_at = millis();
    pop_ms = 0;
    signal_due = true;
    return true;
}
