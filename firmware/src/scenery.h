#pragma once
#include <stdint.h>
#include <time.h>

// What the hour, the season and a few days of the year change: the scenery
// behind the clock (scenery_view.h), Clawd's colour and how much he moves, and
// what he greets you with (clawd_director.cpp). Pure: the date in, the
// Scenery out. Each part has its switch in the app, together as payload `dc`.
#define SCENERY_GREETING 0x01   // a sign on your first sign of life in the morning
#define SCENERY_EVENING  0x02   // a softer colour and fewer acts from 19:00, nearly still from 22:00 to 6:00
#define SCENERY_STARS    0x04   // stars behind the clock at night
#define SCENERY_DAYS     0x08   // New Year, Halloween, Christmas
#define SCENERY_SEASON_SHIFT 4  // then a SeasonPick
enum SeasonPick : uint8_t { SEASON_OFF, SEASON_AUTO, SEASON_WINTER, SEASON_SPRING, SEASON_SUMMER, SEASON_AUTUMN, SEASON_PICKS };
#define SCENERY_DEFAULT  (SCENERY_GREETING | SCENERY_EVENING | SCENERY_STARS | SCENERY_DAYS | (SEASON_AUTO << SCENERY_SEASON_SHIFT))

enum Sky : uint8_t { SKY_NONE, SKY_SNOW, SKY_PETALS, SKY_SUN, SKY_LEAVES, SKY_FIREWORKS };

struct Scenery {
    Sky      sky;
    bool     stars;
    bool     lights;        // a string of lights along the top
    bool     sail;          // he takes the boat out more often
    uint8_t  calm;          // 0, 1 = fewer acts, 2 = nearly still (clawd_set_calm)
    bool     midnight;      // the first minutes of the year
    int16_t  year, day;     // day of the year
    uint32_t clawd;         // his colour, 0 = his own
    char     greeting[24];  // "" = none now
};

int  scenery_clamp(int opts);             // out of range = the default
// `t` is local time, NULL while it isn't known: nothing then.
void scenery_at(int opts, const struct tm* t, Scenery* out);

// The one in force; scenery_tick() (clawd_prefs.cpp) keeps it.
const Scenery& scenery_now(void);
bool scenery_set(const Scenery& s);       // true when anything changed
