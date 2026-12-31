#include "sessions.h"

#include <ArduinoJson.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define TURN 6.2831853f

bool sessions_parse(const char* json, SessionList* out) {
    JsonDocument msg;
    if (deserializeJson(msg, json) != DeserializationError::Ok || !msg["s"].is<JsonArray>()) return false;
    SessionList l = {};
    for (JsonVariant v : msg["s"].as<JsonArray>()) {
        const int id = v[0] | 0, look = v[1] | -1, state = v[2] | -1, number = v[4] | 0;
        if (l.count == SES_MAX) break;
        if (id < 1 || id > 255 || look < 0 || look >= SES_MAX || state < 0 || state >= SES_STATE_COUNT) continue;
        Session& s = l.s[l.count++];
        s.id = (uint8_t)id;
        s.look = (uint8_t)look;
        s.state = (uint8_t)state;
        s.number = (uint8_t)(number < 0 || number > 99 ? 0 : number);
        snprintf(s.name, sizeof(s.name), "%s", v[3] | "");
    }
    const int more = msg["m"] | 0;
    l.more = (uint8_t)(more < 0 ? 0 : more > 99 ? 99 : more);
    *out = l;
    return true;
}

int sessions_count(const SessionList& l, SesState state) {
    int n = 0;
    for (int i = 0; i < l.count; i++) n += l.s[i].state == state;
    return n;
}

void sessions_label(const Session& s, int count, char* out, size_t n) {
    const int room = count < 5 ? 10 : count < 7 ? 8 : count < 8 ? 6 : 5;
    char number[5] = "";
    if (s.name[0] && s.number) snprintf(number, sizeof(number), " %d", s.number);
    int keep = room - (int)strlen(number);
    if (keep > (int)strlen(s.name)) keep = (int)strlen(s.name);
    while (keep > 0 && strchr(" -_.", s.name[keep - 1])) keep--;
    snprintf(out, n, "%.*s%s", keep, s.name, number);
}

// ---- Places ----
// Spread by hand of a search: far enough apart all the way round, at uneven
// angles and distances. Angles go up from 0.
struct Place { float angle, far; };
static const Place P1[][1] = { { { .4f, .4f } }, { { 2.4f, .7f } }, { { 4.4f, .2f } } };
static const Place P2[][2] = { { { 0, .94f }, { 4.89f, .32f } }, { { 0, .99f }, { 1.67f, .39f } },
                               { { 0, .2f }, { 4.78f, 1 } } };
static const Place P3[][3] = { { { 0, .24f }, { 1.49f, 1 }, { 4.89f, .6f } },
                               { { 0, .16f }, { 2.3f, .36f }, { 3.49f, 1 } },
                               { { 0, .77f }, { 1.73f, .34f }, { 5, 0 } } };
static const Place P4[][4] = { { { 0, .47f }, { 2.49f, .78f }, { 3.7f, .8f }, { 4.86f, .03f } },
                               { { 0, 1 }, { 2.31f, .57f }, { 3.84f, .61f }, { 5.13f, .15f } },
                               { { 0, .23f }, { 1.39f, 1 }, { 3.79f, .24f }, { 5.09f, 1 } } };
static const Place P5[][5] = {
    { { 0, .44f }, { 1.1f, 1 }, { 2.14f, .96f }, { 3.35f, .37f }, { 4.43f, 1 } },
    { { 0, .93f }, { 1.04f, .94f }, { 2.77f, .29f }, { 3.9f, 1 }, { 4.97f, .12f } },
    { { 0, 1 }, { 1.82f, 1 }, { 2.91f, .75f }, { 4.06f, .03f }, { 5.19f, .8f } } };
static const Place P6[][6] = {
    { { 0, .92f }, { .93f, .99f }, { 1.98f, .22f }, { 3.48f, .7f }, { 4.48f, 0 }, { 5.36f, 1 } },
    { { 0, .81f }, { 1.07f, 1 }, { 2.51f, .09f }, { 3.4f, 1 }, { 4.19f, .96f }, { 5.06f, .83f } },
    { { 0, 1 }, { 1.54f, .88f }, { 2.54f, .35f }, { 3.56f, .71f }, { 4.37f, 1 }, { 5.32f, 0 } } };
static const Place P7[][7] = {
    { { 0, .18f }, { .81f, 1 }, { 2.28f, 1 }, { 3.01f, .48f }, { 3.76f, 1 }, { 4.45f, 1 }, { 5.26f, .86f } },
    { { 0, 1 }, { .75f, 0 }, { 1.77f, .69f }, { 2.61f, .92f }, { 3.94f, .47f }, { 4.69f, 1 }, { 5.46f, 0 } },
    { { 0, .21f }, { 1.1f, .76f }, { 1.9f, .66f }, { 2.82f, 0 }, { 4.06f, .81f }, { 4.83f, .71f }, { 5.56f, 1 } } };
static const Place P8[][8] = {
    { { 0, .36f }, { .73f, 1 }, { 1.88f, .16f }, { 2.55f, 1 }, { 3.16f, .01f }, { 4.09f, .28f }, { 4.78f, 1 },
      { 5.36f, 0 } },
    { { 0, .75f }, { .7f, .33f }, { 2, .77f }, { 2.66f, .79f }, { 3.49f, .95f }, { 4.19f, 0 }, { 4.76f, 1 },
      { 5.56f, .86f } },
    { { 0, 0 }, { .2f, 1 }, { 1.07f, .37f }, { 1.7f, 1 }, { 2.34f, 1 }, { 3.03f, 1 }, { 3.76f, .6f },
      { 4.52f, .1f } } };

static const Place* places(int count, int layout) {
    switch (count) {
    case 1:  return P1[layout];
    case 2:  return P2[layout];
    case 3:  return P3[layout];
    case 4:  return P4[layout];
    case 5:  return P5[layout];
    case 6:  return P6[layout];
    case 7:  return P7[layout];
    default: return P8[layout];
    }
}

static float wrap(float a) {   // to -pi..pi
    while (a > TURN / 2) a -= TURN;
    while (a < -TURN / 2) a += TURN;
    return a;
}

void sky_follow(Sky* sky, const SessionList& l, uint8_t layout) {
    const Sky was = *sky;
    const int n = l.count;
    const Place* to = places(n, layout % SES_LAYOUTS);
    // The ones that stay, in the order they are met going round.
    int     stay[SES_MAX], stays = 0;    // into l.s
    float   at[SES_MAX] = {};            // their angles, 0 to a turn
    bool    known[SES_MAX] = {};
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < was.count; j++) {
            if (was.p[j].id != l.s[i].id) continue;
            known[i] = true;
            sky->p[i] = was.p[j];
            float a = fmodf(was.p[j].to_angle, TURN);
            if (a < 0) a += TURN;
            int k = stays++;
            for (; k > 0 && at[k - 1] > a; k--) { at[k] = at[k - 1]; stay[k] = stay[k - 1]; }
            at[k] = a;
            stay[k] = i;
        }
    }
    sky->count = (uint8_t)n;
    if (n == 0) return;
    // Which places they take: in the same order round, so nobody crosses a
    // neighbour on the way, for the least travel. The new ones get the rest.
    int   place_of[SES_MAX];
    float best = 1e9f;
    for (int mask = 0; mask < 1 << n; mask++) {
        int chosen[SES_MAX], m = 0;
        for (int b = 0; b < n; b++) if (mask & (1 << b)) chosen[m++] = b;
        if (m != stays) continue;
        for (int r = 0; r < (m ? m : 1); r++) {
            float cost = 0;
            for (int k = 0; k < m; k++) {
                const float d = wrap(to[chosen[(k + r) % m]].angle - at[k]);
                cost += d * d;
            }
            if (cost >= best) continue;
            best = cost;
            int free_at = 0, next_new = 0;
            bool taken[SES_MAX] = {};
            for (int k = 0; k < m; k++) { place_of[stay[k]] = chosen[(k + r) % m]; taken[chosen[(k + r) % m]] = true; }
            for (; next_new < n; next_new++) {
                if (known[next_new]) continue;
                while (taken[free_at]) free_at++;
                place_of[next_new] = free_at++;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        Planet& p = sky->p[i];
        const Place& t = to[place_of[i]];
        p.id = l.s[i].id;
        p.to_far = t.far;
        if (known[i]) {
            p.to_angle = p.angle + wrap(t.angle - p.angle);
        } else {
            p.angle = p.to_angle = t.angle;
            p.far = 2.2f;
        }
    }
}

bool sky_glide(Sky* sky, uint32_t ms) {
    const float k = 1 - expf(-(float)ms / 700);
    bool moving = false;
    for (int i = 0; i < sky->count; i++) {
        Planet& p = sky->p[i];
        p.angle += (p.to_angle - p.angle) * k;
        p.far += (p.to_far - p.far) * k;
        if (fabsf(p.to_angle - p.angle) > .004f || fabsf(p.to_far - p.far) > .004f) { moving = true; continue; }
        p.angle = p.to_angle;
        p.far = p.to_far;
    }
    return moving;
}

// ---- Clawd ----
const char* sessions_act(const SessionList& l, bool busy, bool lively, uint32_t slot) {
    if (sessions_count(l, SES_WAITING)) return "pointing";
    if (l.count == 0) return !lively ? NULL : slot % 2 ? "sailing scene" : "cloud";
    if (sessions_count(l, SES_DONE) == l.count) {
        // All done: he plays, with rests between.
        static const char* const FUN[] = { "dancing", "skateboard", "basketball", "soccer" };
        return lively && slot % 2 == 0 ? FUN[slot / 2 % 4] : NULL;
    }
    // Too wide a scene once the planets crowd him.
    if (lively && busy && l.count < 6 && sessions_count(l, SES_WORKING) == l.count && slot % 2) return "racing car";
    return "laptop";
}

SesNews sessions_news(const SessionList& before, const SessionList& now, uint8_t* id) {
    SesNews news = SES_NO_NEWS;
    for (int i = 0; i < now.count; i++) {
        const Session* was = NULL;
        for (int j = 0; j < before.count; j++)
            if (before.s[j].id == now.s[i].id) was = &before.s[j];
        if (was && was->state != SES_DONE && now.s[i].state == SES_DONE) {
            *id = now.s[i].id;
            return SES_FINISHED;
        }
        if (!was) {
            *id = now.s[i].id;
            news = SES_OPENED;
        }
    }
    return news;
}
