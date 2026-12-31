// pwr_button and level_step: PWR on a board that switches itself off, and the
// brightness and volume steps.
//   pio test -d firmware -e native -f test_pwr_button
#include <unity.h>
#include "level_step.h"
#include "pwr_button.h"

void setUp(void) {}
void tearDown(void) {}

static PwrEvent press(PwrButton* b, uint32_t t, bool at_once = false) {
    return pwr_button_step(b, true, false, true, at_once, t);   // both edges come at the release
}
static PwrEvent wait(PwrButton* b, uint32_t t) { return pwr_button_step(b, false, false, false, false, t); }
static PwrEvent hold(PwrButton* b, uint32_t t) { return pwr_button_step(b, false, true, false, false, t); }
static PwrEvent let_go(PwrButton* b, uint32_t t) { return pwr_button_step(b, false, false, true, false, t); }

static void test_one_press_waits_for_a_second(void) {
    PwrButton b = {};
    TEST_ASSERT_EQUAL(PWR_NOTHING, press(&b, 1000));
    TEST_ASSERT_EQUAL(PWR_NOTHING, wait(&b, 1000 + PWR_DOUBLE_MS - 1));
    TEST_ASSERT_EQUAL(PWR_PRESS, wait(&b, 1000 + PWR_DOUBLE_MS));
    TEST_ASSERT_EQUAL(PWR_NOTHING, wait(&b, 9000));
}

static void test_two_presses(void) {
    PwrButton b = {};
    press(&b, 1000);
    TEST_ASSERT_EQUAL(PWR_DOUBLE_PRESS, press(&b, 1200));
    TEST_ASSERT_EQUAL(PWR_NOTHING, wait(&b, 5000));
}

static void test_fast_presses_step_while_the_bar_is_up(void) {
    PwrButton b = {};
    for (uint32_t t = 1000; t < 2000; t += 150) TEST_ASSERT_EQUAL(PWR_PRESS, press(&b, t, true));
}

static void test_a_hold_counts_down_and_switches_off_on_release(void) {
    PwrButton b = {};
    TEST_ASSERT_EQUAL(PWR_COUNTING, hold(&b, 1000));
    TEST_ASSERT_EQUAL_INT(3, pwr_button_secs_left(&b, 1000));
    TEST_ASSERT_EQUAL_INT(2, pwr_button_secs_left(&b, 2000));
    TEST_ASSERT_EQUAL_INT(1, pwr_button_secs_left(&b, 3999));
    TEST_ASSERT_EQUAL(PWR_NOTHING, wait(&b, 3999));
    TEST_ASSERT_EQUAL(PWR_COUNTED, wait(&b, 4000));
    TEST_ASSERT_EQUAL(PWR_NOTHING, wait(&b, 4500));
    TEST_ASSERT_EQUAL(PWR_OFF, let_go(&b, 4600));
}

static void test_still_held_switches_off_anyway(void) {
    PwrButton b = {};
    hold(&b, 1000);
    wait(&b, 4000);
    TEST_ASSERT_EQUAL(PWR_OFF, wait(&b, 4000 + PWR_LET_GO_MS));
}

static void test_letting_go_early_cancels(void) {
    PwrButton b = {};
    hold(&b, 1000);
    TEST_ASSERT_EQUAL(PWR_CANCELLED, let_go(&b, 3900));
    TEST_ASSERT_EQUAL(PWR_NOTHING, wait(&b, 9000));
}

static void test_a_press_then_a_hold_is_a_hold(void) {
    PwrButton b = {};
    press(&b, UINT32_MAX - 100);   // across the millis() wrap
    TEST_ASSERT_EQUAL(PWR_COUNTING, hold(&b, 50));
    TEST_ASSERT_EQUAL(PWR_CANCELLED, let_go(&b, 500));
}

static void test_levels(void) {
    TEST_ASSERT_EQUAL_INT(90, level_step_up(80));
    TEST_ASSERT_EQUAL_INT(10, level_step_up(5));
    TEST_ASSERT_EQUAL_INT(80, level_step_up(73));
    TEST_ASSERT_EQUAL_INT(10, level_step_up(100));
    TEST_ASSERT_EQUAL_INT(90, level_step_down(100));
    TEST_ASSERT_EQUAL_INT(70, level_step_down(73));
    TEST_ASSERT_EQUAL_INT(100, level_step_down(10));
    // Full is the level the board was tuned to; lower only ever gets quieter.
    TEST_ASSERT_EQUAL_INT(77, volume_codec(77, 100));
    for (int p = 20; p <= 100; p += 10) TEST_ASSERT_TRUE(volume_codec(77, p) > volume_codec(77, p - 10));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, -25.0f, volume_db(10));
    TEST_ASSERT_EQUAL_INT(0, volume_codec(5, 10));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_one_press_waits_for_a_second);
    RUN_TEST(test_two_presses);
    RUN_TEST(test_fast_presses_step_while_the_bar_is_up);
    RUN_TEST(test_a_hold_counts_down_and_switches_off_on_release);
    RUN_TEST(test_still_held_switches_off_anyway);
    RUN_TEST(test_letting_go_early_cancels);
    RUN_TEST(test_a_press_then_a_hold_is_a_hold);
    RUN_TEST(test_levels);
    return UNITY_END();
}
