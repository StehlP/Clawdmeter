// What the date and the hour change (scenery.h).
//   pio test -d firmware -e native -f test_scenery
#include <unity.h>
#include <string.h>
#include "scenery.h"

void setUp(void) {}
void tearDown(void) {}

static Scenery at(int year, int month, int day, int h, int min = 30, int opts = SCENERY_DEFAULT) {
    struct tm t = {};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = h;
    t.tm_min = min;
    Scenery s;
    scenery_at(opts, &t, &s);
    return s;
}

static void test_the_hours(void) {
    Scenery s = at(2026, 5, 12, 8);
    TEST_ASSERT_EQUAL_STRING("Good morning!", s.greeting);
    TEST_ASSERT_EQUAL(0, s.calm);
    TEST_ASSERT_FALSE(s.stars);
    s = at(2026, 5, 12, 14);
    TEST_ASSERT_EQUAL_STRING("", s.greeting);
    TEST_ASSERT_EQUAL_HEX32(0, s.clawd);
    s = at(2026, 5, 12, 20);
    TEST_ASSERT_EQUAL(1, s.calm);
    TEST_ASSERT_TRUE(s.clawd != 0);
    TEST_ASSERT_FALSE(s.stars);
    static const int NIGHT[] = { 22, 23, 0, 5 };
    for (int h : NIGHT) {
        s = at(2026, 5, 12, h);
        TEST_ASSERT_EQUAL(2, s.calm);
        TEST_ASSERT_TRUE(s.stars);
    }
}

static void test_the_seasons(void) {
    TEST_ASSERT_EQUAL(SKY_SNOW, at(2027, 1, 15, 14).sky);
    TEST_ASSERT_EQUAL(SKY_SNOW, at(2027, 3, 19, 14).sky);
    TEST_ASSERT_EQUAL(SKY_PETALS, at(2027, 3, 20, 14).sky);
    TEST_ASSERT_EQUAL(SKY_SUN, at(2027, 6, 21, 14).sky);
    TEST_ASSERT_TRUE(at(2027, 6, 21, 14).sail);
    TEST_ASSERT_EQUAL(SKY_NONE, at(2027, 7, 1, 23).sky);
    TEST_ASSERT_EQUAL(SKY_LEAVES, at(2027, 9, 22, 14).sky);
    TEST_ASSERT_EQUAL(SKY_SNOW, at(2027, 12, 21, 14).sky);
    // One picked in the app stays all year; none is none.
    TEST_ASSERT_EQUAL(SKY_LEAVES, at(2027, 1, 15, 14, 0, SEASON_AUTUMN << SCENERY_SEASON_SHIFT).sky);
    TEST_ASSERT_EQUAL(SKY_NONE, at(2027, 1, 15, 14, 0, 0x0F).sky);
}

static void test_the_special_days(void) {
    TEST_ASSERT_EQUAL(SKY_SNOW, at(2026, 12, 31, 17).sky);
    Scenery s = at(2026, 12, 31, 23);
    TEST_ASSERT_EQUAL(SKY_FIREWORKS, s.sky);
    TEST_ASSERT_EQUAL(0, s.calm);
    TEST_ASSERT_FALSE(s.midnight);
    s = at(2027, 1, 1, 0, 0);
    TEST_ASSERT_TRUE(s.midnight);
    TEST_ASSERT_EQUAL_STRING("Happy 2027!", s.greeting);
    TEST_ASSERT_FALSE(at(2027, 1, 1, 0, 10).midnight);
    TEST_ASSERT_EQUAL_STRING("Happy 2027!", at(2027, 1, 1, 9).greeting);
    TEST_ASSERT_EQUAL(SKY_FIREWORKS, at(2027, 1, 1, 15).sky);
    s = at(2027, 10, 31, 20);
    TEST_ASSERT_EQUAL_HEX32(0x9b5de5, s.clawd);
    TEST_ASSERT_TRUE(s.stars);
    s = at(2027, 12, 25, 9);
    TEST_ASSERT_TRUE(s.lights);
    TEST_ASSERT_EQUAL_STRING("Merry Christmas!", s.greeting);
}

static void test_each_part_switches_off(void) {
    const int all = SCENERY_DEFAULT;
    TEST_ASSERT_EQUAL_STRING("", at(2027, 5, 1, 8, 0, all & ~SCENERY_GREETING).greeting);
    TEST_ASSERT_EQUAL(0, at(2027, 5, 1, 23, 0, all & ~SCENERY_EVENING).calm);
    TEST_ASSERT_EQUAL_HEX32(0, at(2027, 5, 1, 23, 0, all & ~SCENERY_EVENING).clawd);
    TEST_ASSERT_FALSE(at(2027, 5, 1, 23, 0, all & ~SCENERY_STARS).stars);
    const Scenery s = at(2027, 1, 1, 0, 0, all & ~SCENERY_DAYS);
    TEST_ASSERT_FALSE(s.midnight);
    TEST_ASSERT_EQUAL(SKY_SNOW, s.sky);
    TEST_ASSERT_EQUAL(SCENERY_DEFAULT, scenery_clamp(0x60));
    TEST_ASSERT_EQUAL(SCENERY_DEFAULT, scenery_clamp(-1));
    TEST_ASSERT_EQUAL(0, scenery_clamp(0));
    Scenery none;
    scenery_at(all, nullptr, &none);          // no time yet
    TEST_ASSERT_EQUAL(SKY_NONE, none.sky);
    TEST_ASSERT_EQUAL_STRING("", none.greeting);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_the_hours);
    RUN_TEST(test_the_seasons);
    RUN_TEST(test_the_special_days);
    RUN_TEST(test_each_part_switches_off);
    return UNITY_END();
}
