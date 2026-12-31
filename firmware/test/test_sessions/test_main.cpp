// sessions: the app's sessions message, the planets' places and what Clawd does.
//   pio test -d firmware -e native -f test_sessions
#include <unity.h>
#include <math.h>
#include <string.h>
#include "sessions.h"

void setUp(void) {}
void tearDown(void) {}

static SessionList with(int n, uint8_t state) {
    SessionList l = {};
    l.count = (uint8_t)n;
    for (int i = 0; i < n; i++) l.s[i] = Session{ (uint8_t)(i + 1), (uint8_t)i, state, 0, "A" };
    return l;
}

static void test_message(void) {
    SessionList l = {};
    TEST_ASSERT_TRUE(sessions_parse("{\"m\":2,\"s\":[[1,0,2,\"CLAWDMETER\",0],[9,7,0,\"SITE\",2]]}", &l));
    TEST_ASSERT_EQUAL_INT(2, l.count);
    TEST_ASSERT_EQUAL_INT(2, l.more);
    TEST_ASSERT_EQUAL_STRING("CLAWDMETER", l.s[0].name);
    TEST_ASSERT_EQUAL_INT(SES_DONE, l.s[0].state);
    TEST_ASSERT_EQUAL_INT(9, l.s[1].id);
    TEST_ASSERT_EQUAL_INT(7, l.s[1].look);
    // Something else, or a bad planet, changes nothing or stays out.
    TEST_ASSERT_FALSE(sessions_parse("nope", &l));
    TEST_ASSERT_FALSE(sessions_parse("{\"on\":1}", &l));
    TEST_ASSERT_EQUAL_INT(2, l.count);
    TEST_ASSERT_TRUE(sessions_parse("{\"s\":[[0,0,0,\"\"],[1,8,0,\"\"],[2,0,3,\"\"],[3,1,1,\"A NAME TOO LONG\"]]}", &l));
    TEST_ASSERT_EQUAL_INT(1, l.count);
    TEST_ASSERT_EQUAL_STRING("A NAME TOO", l.s[0].name);
    TEST_ASSERT_TRUE(sessions_parse("{\"s\":[]}", &l));
    TEST_ASSERT_EQUAL_INT(0, l.count);
}

static void test_labels(void) {
    char t[16];
    Session s = { 1, 0, SES_DONE, 0, "CLAWDMETER" };
    sessions_label(s, 3, t, sizeof(t));
    TEST_ASSERT_EQUAL_STRING("CLAWDMETER", t);
    sessions_label(s, 8, t, sizeof(t));
    TEST_ASSERT_EQUAL_STRING("CLAWD", t);
    s.number = 2;
    sessions_label(s, 6, t, sizeof(t));
    TEST_ASSERT_EQUAL_STRING("CLAWDM 2", t);
    strcpy(s.name, "SITE-WEB");
    s.number = 0;
    sessions_label(s, 8, t, sizeof(t));
    TEST_ASSERT_EQUAL_STRING("SITE", t);
    s.name[0] = '\0';
    s.number = 2;
    sessions_label(s, 2, t, sizeof(t));
    TEST_ASSERT_EQUAL_STRING("", t);
}

// Whatever comes and goes, everyone gets a place of their own and nobody who
// stays goes the long way round.
static void test_places(void) {
    Sky sky;
    uint32_t seed = 7;
    SessionList l = {};
    uint8_t next = 1;
    for (int round = 0; round < 300; round++) {
        seed = seed * 1103515245u + 12345u;
        if (l.count == SES_MAX || (l.count && seed >> 16 & 1)) {
            const int gone = (int)(seed >> 20) % l.count;
            for (int i = gone; i + 1 < l.count; i++) l.s[i] = l.s[i + 1];
            l.count--;
        } else {
            l.s[l.count++] = Session{ next, 0, SES_WORKING, 0, "" };
            next = next == 255 ? 1 : next + 1;
        }
        sky_follow(&sky, l, (uint8_t)(round % SES_LAYOUTS));
        TEST_ASSERT_EQUAL_INT(l.count, sky.count);
        for (int i = 0; i < l.count; i++) {
            TEST_ASSERT_EQUAL_INT(l.s[i].id, sky.p[i].id);
            TEST_ASSERT_TRUE(fabsf(sky.p[i].to_angle - sky.p[i].angle) < 3.15f);
            for (int j = 0; j < i; j++) {
                const float d = fabsf(remainderf(sky.p[i].to_angle - sky.p[j].to_angle, 6.2831853f));
                TEST_ASSERT_TRUE(d > .19f);
            }
        }
        for (int k = 0; k < 100; k++) sky_glide(&sky, 200);
        TEST_ASSERT_FALSE(sky_glide(&sky, 200));
    }
}

static void test_clawd(void) {
    SessionList l = with(3, SES_WORKING);
    TEST_ASSERT_EQUAL_STRING("laptop", sessions_act(l, false, true, 1));
    TEST_ASSERT_EQUAL_STRING("racing car", sessions_act(l, true, true, 1));
    TEST_ASSERT_EQUAL_STRING("laptop", sessions_act(l, true, false, 1));
    TEST_ASSERT_EQUAL_STRING("laptop", sessions_act(with(6, SES_WORKING), true, true, 1));
    l.s[1].state = SES_WAITING;                          // always, and only this
    for (uint32_t slot = 0; slot < 9; slot++) TEST_ASSERT_EQUAL_STRING("pointing", sessions_act(l, true, true, slot));
    l = with(2, SES_DONE);
    TEST_ASSERT_EQUAL_STRING("dancing", sessions_act(l, false, true, 0));
    TEST_ASSERT_NULL(sessions_act(l, false, true, 1));
    TEST_ASSERT_EQUAL_STRING("skateboard", sessions_act(l, false, true, 2));
    TEST_ASSERT_NULL(sessions_act(l, false, false, 0));
    TEST_ASSERT_EQUAL_STRING("cloud", sessions_act(with(0, 0), false, true, 0));
}

static void test_news(void) {
    SessionList a = with(2, SES_WORKING), b = a;
    uint8_t id = 0;
    TEST_ASSERT_EQUAL_INT(SES_NO_NEWS, sessions_news(a, b, &id));
    b = with(3, SES_WORKING);
    TEST_ASSERT_EQUAL_INT(SES_OPENED, sessions_news(a, b, &id));
    TEST_ASSERT_EQUAL_INT(3, id);
    b.s[0].state = SES_DONE;
    TEST_ASSERT_EQUAL_INT(SES_FINISHED, sessions_news(a, b, &id));
    TEST_ASSERT_EQUAL_INT(1, id);
    TEST_ASSERT_EQUAL_INT(SES_NO_NEWS, sessions_news(b, b, &id));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_message);
    RUN_TEST(test_labels);
    RUN_TEST(test_places);
    RUN_TEST(test_clawd);
    RUN_TEST(test_news);
    return UNITY_END();
}
