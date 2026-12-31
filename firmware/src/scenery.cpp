#include "scenery.h"
#include <stdio.h>
#include <string.h>

int scenery_clamp(int opts) {
    return opts < 0 || (opts >> SCENERY_SEASON_SHIFT) >= SEASON_PICKS ? SCENERY_DEFAULT : opts;
}

static SeasonPick season_of(int month, int mday) {   // month 1-12, northern hemisphere
    const int d = month * 100 + mday;
    if (d < 320 || d >= 1221) return SEASON_WINTER;
    return d < 621 ? SEASON_SPRING : d < 922 ? SEASON_SUMMER : SEASON_AUTUMN;
}

void scenery_at(int opts, const struct tm* t, Scenery* out) {
    memset(out, 0, sizeof(*out));            // compared whole by scenery_set
    if (!t) return;
    opts = scenery_clamp(opts);
    const int month = t->tm_mon + 1, h = t->tm_hour, date = month * 100 + t->tm_mday;
    const bool night = h >= 22 || h < 6;
    const bool days = opts & SCENERY_DAYS;
    const bool eve = days && date == 1231 && h >= 18, first = days && date == 101;
    const bool halloween = days && date == 1031, christmas = days && (date == 1224 || date == 1225);
    out->year = (int16_t)(t->tm_year + 1900);
    out->day = (int16_t)t->tm_yday;

    if (opts & SCENERY_EVENING) {
        out->calm = night ? 2 : h >= 19 ? 1 : 0;
        out->clawd = night ? 0x8f5140 : h >= 19 ? 0xb9664d : 0;
    }
    out->stars = (opts & SCENERY_STARS) && night;

    int season = opts >> SCENERY_SEASON_SHIFT;
    if (season == SEASON_AUTO) season = season_of(month, t->tm_mday);
    switch (season) {
    case SEASON_WINTER: out->sky = SKY_SNOW; break;
    case SEASON_SPRING: out->sky = SKY_PETALS; break;
    case SEASON_SUMMER: out->sky = h >= 21 || h < 6 ? SKY_NONE : SKY_SUN; out->sail = true; break;
    case SEASON_AUTUMN: out->sky = SKY_LEAVES; break;
    default: break;
    }

    if (eve || (first && h < 6)) { out->calm = 0; out->clawd = 0; }   // nobody's tired tonight
    if (eve || first) out->sky = SKY_FIREWORKS;
    if (halloween) { out->sky = SKY_NONE; out->stars = true; out->calm = 0; out->clawd = 0x9b5de5; }
    if (christmas) { out->sky = SKY_SNOW; out->lights = true; }
    out->midnight = first && h == 0 && t->tm_min < 10;

    if (out->midnight || (h >= 6 && h < 11)) {
        if (first) snprintf(out->greeting, sizeof(out->greeting), "Happy %d!", out->year);
        else if (halloween) strcpy(out->greeting, "Happy Halloween!");
        else if (days && date == 1225) strcpy(out->greeting, "Merry Christmas!");
        else if (opts & SCENERY_GREETING) strcpy(out->greeting, "Good morning!");
    }
}

static Scenery now_on = {};
const Scenery& scenery_now(void) { return now_on; }
bool scenery_set(const Scenery& s) {
    if (memcmp(&now_on, &s, sizeof(s)) == 0) return false;
    memcpy(&now_on, &s, sizeof(s));
    return true;
}
