#include "scenery_view.h"
#include "scenery.h"
#include "clawd_policy.h"
#include "hal/board_caps.h"
#include "idle.h"
#include "theme.h"
#include <string.h>

#define STEP_MS   110
#define DRIFTERS  18
#define STARS     26
#define COLS_MAX  320
#define PILE_MAX  4
#define BURSTS    4
#define BURST_END 13
#define SUN_CELLS 13

struct Drifter { int16_t x, y; uint8_t kind, beat; };      // in cells
struct Star    { int16_t x, y; bool big, bright; };        // in pixels
struct Burst   { int16_t x, y, top; int8_t age; uint8_t color, wait; };   // x, y, top in cells

static lv_obj_t* sky = nullptr;
static Scenery   shown;                 // what the parts below were made for
static int       W, H, u;               // the screen, and one square
static int       cols, rows;            // the screen in squares
static lv_area_t digits_at, date_at;
static bool      ground;
static Drifter   drift[DRIFTERS];
static Star      stars[STARS];
static uint8_t   pile[COLS_MAX];
static Burst     bursts[BURSTS];
static int       sun_u, sun_x, sun_y;   // sun_u 0 = no room for it
static int       lights_y, lights_sag;  // in cells
static uint32_t  stepped = 0;
static uint8_t   beat = 0;
static ClawdRng  rng;

static int rnd(int lo, int hi) { return lo + (int)clawd_rng_range(&rng, 0, (uint32_t)(hi - lo)); }

static const uint32_t BURST_COLORS[] = { 0xf2c14e, 0xe8607a, 0x6cb4ee, 0x8fd694, 0xc490e4, 0xf2894e };
static const uint32_t LIGHT_COLORS[] = { 0xe5484d, 0xf2c14e, 0x4cb782, 0x5b9be8 };
static const uint32_t LEAF_COLORS[]  = { 0xc8602c, 0xd99a3a, 0xa8442f };
static const uint32_t PETAL_COLORS[] = { 0xf0a6c0, 0xf7cbd9, 0xe88aae };

// Eight rays, a circle in tenths.
static const int8_t RAYS[8][2] = { { 10, 0 }, { 7, 7 }, { 0, 10 }, { -7, 7 }, { -10, 0 }, { -7, -7 }, { 0, -10 }, { 7, -7 } };

static const char* const SUN[2][SUN_CELLS] = {
    { "......#......", "......#......", "..#.......#..", "....#####....", "...#######...", "...#######...", "##.#######.##",
      "...#######...", "...#######...", "....#####....", "..#.......#..", "......#......", "......#......" },
    { ".............", ".#....#....#.", "..#.......#..", "....#####....", "...#######...", "...#######...", ".#.#######.#.",
      "...#######...", "...#######...", "....#####....", "..#.......#..", ".#....#....#.", "............." },
};

// White on a dark panel; on a light one, grey, or it wouldn't show.
static lv_color_t white(void) {
    return lv_color_brightness(THEME_BG) > 128 ? lv_color_mix(THEME_DIM, THEME_BG, 150) : THEME_TEXT;
}
static lv_color_t faded(lv_color_t c, uint8_t keep) { return lv_color_mix(c, THEME_BG, keep); }

// ─── Drawing ─────────────────────────────────────────────────────────────────
static lv_layer_t* layer;
static lv_area_t   clip;
static lv_draw_rect_dsc_t dsc;

static void box(int x, int y, int w, int h, lv_color_t c) {
    const lv_area_t a = { x, y, x + w - 1, y + h - 1 };
    if (a.x2 < clip.x1 || a.x1 > clip.x2 || a.y2 < clip.y1 || a.y1 > clip.y2) return;
    dsc.bg_color = c;
    lv_draw_rect(layer, &dsc, &a);
}
static void cell(int cx, int cy, lv_color_t c) { box(cx * u, cy * u, u, u, c); }

static void draw_drifter(const Drifter& d) {
    switch (shown.sky) {
    case SKY_SNOW:
        cell(d.x, d.y, faded(white(), d.kind == 0 ? 255 : 170));
        if (d.kind == 0) {                   // a large one, a small cross
            const lv_color_t c = faded(white(), 150);
            cell(d.x - 1, d.y, c); cell(d.x + 1, d.y, c); cell(d.x, d.y - 1, c); cell(d.x, d.y + 1, c);
        }
        break;
    case SKY_PETALS: {
        const lv_color_t c = lv_color_hex(PETAL_COLORS[d.kind % 3]);
        cell(d.x, d.y, c);
        if (d.beat & 4) cell(d.x + 1, d.y, c); else cell(d.x, d.y + 1, c);
        break;
    }
    default: {                               // a leaf, turning over
        const lv_color_t c = lv_color_hex(LEAF_COLORS[d.kind % 3]);
        cell(d.x, d.y, c);
        if (d.beat & 4) { cell(d.x + 1, d.y, c); cell(d.x + 1, d.y - 1, c); cell(d.x - 1, d.y + 1, faded(c, 150)); }
        else            { cell(d.x - 1, d.y, c); cell(d.x - 1, d.y - 1, c); cell(d.x + 1, d.y + 1, faded(c, 150)); }
        break;
    }
    }
}

static int light_y(int cx) {                 // three swags across
    const int swag = cols / 3 + 1, t = cx % swag;
    return lights_y + lights_sag * 4 * t * (swag - t) / (swag * swag);
}

static void draw(lv_event_t* e) {
    layer = lv_event_get_layer(e);
    clip = layer->_clip_area;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_opa = LV_OPA_COVER;

    if (shown.stars) {
        const int s = u > 3 ? u / 2 : u > 1 ? u - 1 : 1;
        for (const Star& st : stars) {
            const lv_color_t c = faded(white(), st.bright ? 235 : 90);
            box(st.x, st.y, s, s, c);
            if (!st.big || !st.bright) continue;
            const lv_color_t arm = faded(white(), 80);
            box(st.x - s, st.y, s, s, arm); box(st.x + s, st.y, s, s, arm);
            box(st.x, st.y - s, s, s, arm); box(st.x, st.y + s, s, s, arm);
        }
    }
    if (shown.sky == SKY_SUN && sun_u) {
        for (int r = 0; r < SUN_CELLS; r++)
            for (int c = 0; c < SUN_CELLS; c++)
                if (SUN[beat >> 3 & 1][r][c] == '#')
                    box(sun_x + c * sun_u, sun_y + r * sun_u, sun_u, sun_u, lv_color_hex(0xf2c14e));
    }
    if (shown.sky == SKY_SNOW || shown.sky == SKY_PETALS || shown.sky == SKY_LEAVES)
        for (const Drifter& d : drift) draw_drifter(d);
    if (shown.sky == SKY_SNOW && ground)
        for (int c = 0; c < cols; c++)
            if (pile[c]) box(c * u, H - pile[c] * u, u, pile[c] * u, faded(white(), 215));
    if (shown.sky == SKY_FIREWORKS)
        for (const Burst& b : bursts) {
            const lv_color_t c = lv_color_hex(BURST_COLORS[b.color]);
            if (b.wait) continue;
            if (b.age < 0) {                 // on its way up
                cell(b.x, b.y, c);
                cell(b.x, b.y + 1, faded(c, 110));
                continue;
            }
            const uint8_t keep = b.age < 7 ? 255 : (uint8_t)(255 - (b.age - 6) * 34);
            for (int ring = 0; ring < 2; ring++) {
                const int r = ring ? b.age : b.age * 3 / 2;
                for (const auto& ray : RAYS) {
                    const int dx = ray[0] * r, dy = ray[1] * r;
                    cell(b.x + (dx + (dx < 0 ? -5 : 5)) / 10, b.y + (dy + (dy < 0 ? -5 : 5)) / 10 + b.age / 6,
                         faded(c, ring ? keep / 2 : keep));
                }
            }
        }
    if (shown.lights) {
        for (int c = 0; c < cols; c++) cell(c, light_y(c), faded(THEME_DIM, 110));
        for (int c = 3, n = 0; c < cols - 1; c += 6, n++) {
            const lv_color_t on = lv_color_hex(LIGHT_COLORS[n % 4]);
            box(c * u, (light_y(c) + 1) * u, 2 * u, 2 * u, ((beat >> 3) + n) & 1 ? on : faded(on, 90));
        }
    }
}

// ─── Moving ──────────────────────────────────────────────────────────────────
static void dirty(int x1, int y1, int x2, int y2) {
    const lv_area_t a = { x1, y1, x2, y2 };
    if (sky) lv_obj_invalidate_area(sky, &a);
}

static void drop(Drifter* d, bool anywhere) {
    d->x = (int16_t)rnd(0, cols - 1);
    d->y = (int16_t)(anywhere ? rnd(-2, rows - 6) : -2);
    d->kind = (uint8_t)rnd(0, 3);
    d->beat = (uint8_t)rnd(0, 63);
}

static void land(int c) {
    if (c < 0) c = 0;
    if (c >= cols) c = cols - 1;
    // It rolls down to a lower neighbour, so no spikes.
    if (c > 0 && pile[c - 1] < pile[c]) c--;
    else if (c < cols - 1 && pile[c + 1] < pile[c]) c++;
    if (pile[c] >= PILE_MAX) return;
    pile[c]++;
    dirty(c * u, H - pile[c] * u, (c + 1) * u - 1, H - 1);
}

static void move_drifter(Drifter* d) {
    d->beat++;
    const int x = d->x, y = d->y;
    const bool snow = shown.sky == SKY_SNOW;
    if (snow ? (d->kind == 0 || d->beat % 2) : d->beat % 2) d->y++;
    if (snow) { if (d->beat % 8 == 0) d->x += rnd(0, 2) - 1; }
    else if (d->beat % 3 == 0) d->x += (d->beat / 12) % 2 ? 1 : (d->beat & 1 ? -1 : 0);   // rocking on its way
    const int floor = snow && ground ? rows - pile[d->x < 0 ? 0 : d->x >= cols ? cols - 1 : d->x] : rows + 2;
    if (d->y >= floor) {
        if (snow && ground) land(d->x);
        drop(d, false);
        dirty((x - 1) * u, (y - 1) * u, (x + 2) * u - 1, (y + 2) * u - 1);
        return;
    }
    if (d->x == x && d->y == y && (snow || d->beat % 4)) return;
    const int x1 = LV_MIN(x, d->x), x2 = LV_MAX(x, d->x);
    dirty((x1 - 1) * u, (y - 1) * u, (x2 + 2) * u - 1, (d->y + 2) * u - 1);
}

static void launch(Burst* b) {
    b->x = (int16_t)rnd(cols / 6, cols * 5 / 6);
    b->y = (int16_t)(rows * 3 / 4);
    b->top = (int16_t)rnd(rows / 6, rows * 2 / 5);
    b->age = -1;
    b->color = (uint8_t)rnd(0, 5);
    b->wait = (uint8_t)rnd(2, 18);
}

static void move_burst(Burst* b) {
    if (b->wait) { b->wait--; return; }
    if (b->age < 0) {
        const int y = b->y;
        b->y = (int16_t)(b->y - 2);
        if (b->y <= b->top) b->age = 0;
        dirty(b->x * u, b->y * u, (b->x + 1) * u - 1, (y + 2) * u - 1);
        return;
    }
    const int r = b->age * 3 / 2 + 3;
    dirty((b->x - r) * u, (b->y - r) * u, (b->x + r + 1) * u - 1, (b->y + r + 4) * u - 1);
    if (++b->age > BURST_END) launch(b);
}

static bool over(const lv_area_t& a, int x, int y, int m) {
    return x > a.x1 - m && x < a.x2 + m && y > a.y1 - m && y < a.y2 + m;
}

static void populate(void) {
    shown = scenery_now();
    for (Drifter& d : drift) drop(&d, true);
    for (Burst& b : bursts) launch(&b);
    bursts[0].wait = 0;
    for (int c = 0; c < cols; c++) pile[c] = (uint8_t)(1 + (rnd(0, 5) == 0));
    for (Star& s : stars) {
        for (int tries = 0; tries < 20; tries++) {
            s.x = (int16_t)rnd(u * 2, W - u * 3);
            s.y = (int16_t)rnd(u * 2, H * 85 / 100);
            if (!over(digits_at, s.x, s.y, u) && !over(date_at, s.x, s.y, u)) break;
        }
        s.big = rnd(0, 4) == 0;
        s.bright = rnd(0, 2) > 0;
    }
    // The sun in the top right corner, clear of the curved glass and the digits.
    const bool round = board_caps().round_panel;
    const int inset = round ? H / 30 : LV_MIN(W, H) / 16;
    for (sun_u = u; sun_u >= 2; sun_u--)
        if (inset + SUN_CELLS * sun_u <= digits_at.y1) break;
    if (sun_u < 2) sun_u = 0;
    sun_x = round ? (W - SUN_CELLS * sun_u) / 2 : W - inset - SUN_CELLS * sun_u;
    sun_y = inset;
    lights_y = round ? rows / 10 : 4;
    lights_sag = (digits_at.y1 / u - lights_y - 4);
    if (lights_sag > 5) lights_sag = 5;
    if (lights_sag < 0) { lights_sag = 0; lights_y = 0; }
    lv_obj_invalidate(sky);
}

void scenery_step(void) {
    if (!sky) return;
    if (memcmp(&shown, &scenery_now(), sizeof(shown)) != 0) {
        const Scenery& n = scenery_now();
        if (n.sky != shown.sky || n.stars != shown.stars || n.lights != shown.lights) populate();
        else shown = n;
    }
    if (idle_is_asleep() || lv_tick_elaps(stepped) < STEP_MS) return;
    stepped = lv_tick_get();
    beat++;
    if (shown.sky == SKY_SNOW || shown.sky == SKY_PETALS || shown.sky == SKY_LEAVES)
        for (Drifter& d : drift) move_drifter(&d);
    if (shown.sky == SKY_FIREWORKS)
        for (Burst& b : bursts) move_burst(&b);
    if (shown.sky == SKY_SUN && sun_u && beat % 8 == 0)
        dirty(sun_x, sun_y, sun_x + SUN_CELLS * sun_u - 1, sun_y + SUN_CELLS * sun_u - 1);
    if (shown.lights && beat % 8 == 0) dirty(0, lights_y * u, W - 1, (lights_y + lights_sag + 4) * u - 1);
    if (shown.stars && beat % 4 == 0) {      // one of them twinkles
        Star& s = stars[rnd(0, STARS - 1)];
        s.bright = !s.bright;
        dirty(s.x - u, s.y - u, s.x + 2 * u, s.y + 2 * u);
    }
}

void scenery_build(lv_obj_t* sheet, lv_obj_t* digits, lv_obj_t* date, bool on_ground) {
    if (board_caps().mono_panel) return;
    lv_obj_update_layout(sheet);
    lv_obj_get_coords(digits, &digits_at);
    lv_obj_get_coords(date, &date_at);
    W = lv_obj_get_width(sheet);
    H = lv_obj_get_height(sheet);
    u = LV_MAX(LV_MIN(W, H) / 80, 2);
    while (W / u >= COLS_MAX) u++;
    cols = (W + u - 1) / u;
    rows = H / u;
    ground = on_ground;
    if (!rng.s) clawd_rng_seed(&rng, lv_tick_get());
    sky = lv_obj_create(sheet);
    lv_obj_remove_style_all(sky);
    lv_obj_remove_flag(sky, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(sky, W, H);
    lv_obj_move_to_index(sky, 0);
    lv_obj_add_event_cb(sky, draw, LV_EVENT_DRAW_MAIN, nullptr);
    populate();
}

void scenery_unbuild(void) { sky = nullptr; }
