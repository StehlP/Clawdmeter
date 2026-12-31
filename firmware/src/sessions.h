#pragma once
#include <stddef.h>
#include <stdint.h>

// The Claude Code sessions under way, as the app follows them: one planet
// each around Clawd (sessions_screen.h). A frame on the OTA characteristic
// (docs/protocol.md "Sessions"). Pure (no LVGL, no Bluetooth), tested by
// test_sessions.

#define SES_OP        0x12   // then JSON
#define SES_MAX       8      // planets
#define SES_NAME      10     // letters of a project's name
#define SES_FRAME_MAX 500
#define SES_LAYOUTS   3      // ways to spread each number of planets

enum SesState : uint8_t { SES_WAITING, SES_WORKING, SES_DONE, SES_STATE_COUNT };

struct Session {
    uint8_t id;                  // 1-255: what a tap sends back
    uint8_t look;                // which planet, 0 to SES_MAX - 1
    uint8_t state;               // SesState
    uint8_t number;              // tells two in one folder apart, 0 = the only one
    char    name[SES_NAME + 1];  // capitals; empty: names are hidden
};

struct SessionList {
    uint8_t count;
    uint8_t more;                // sessions there is no planet for
    Session s[SES_MAX];
};

// False (and `out` untouched) when it isn't this message.
bool sessions_parse(const char* json, SessionList* out);
int  sessions_count(const SessionList& l, SesState state);
// Its name, shorter the more planets there are, with its number if it has one.
void sessions_label(const Session& s, int count, char* out, size_t n);

// ---- Where the planets are ----
// Each on its own ellipse around Clawd: an angle, and how far out it is, from
// 0 (next to him) to 1 (by the panel's edge). They all turn together, so none
// ever crosses another. `at` glides to `to` when one comes or goes.
struct Planet {
    uint8_t id;
    float   angle, far;
    float   to_angle, to_far;
};
struct Sky {
    uint8_t count = 0;
    Planet  p[SES_MAX] = {};     // in the list's order
};
// Follow a new list: places for all of them, each close to where it was; a
// new one comes in from outside. `layout` below SES_LAYOUTS.
void sky_follow(Sky* sky, const SessionList& l, uint8_t layout);
bool sky_glide(Sky* sky, uint32_t ms);   // true while they still move
// The one that keeps clearest of its neighbours all the way round, for eight.
#define SES_CLEAREST 1

// ---- What Clawd does ----
// The act he goes on with. `slot` counts up every so often, for variety;
// `busy`: tool calls are pouring in (signals_activity() 3); `lively`: his
// liveliness allows more than the plain ones. NULL: he stands there.
const char* sessions_act(const SessionList& l, bool busy, bool lively, uint32_t slot);
// What just happened, for a single act: a session finished, or one opened.
enum SesNews : uint8_t { SES_NO_NEWS, SES_OPENED, SES_FINISHED };
SesNews sessions_news(const SessionList& before, const SessionList& now, uint8_t* id);
