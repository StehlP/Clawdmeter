// button_press and level_step: one press, two presses and a hold of a button,
// the countdown to power-off, and the brightness and volume steps.
//   pio test -d firmware -e native -f test_button_press
#include <unity.h>
#include "level_step.h"
#include "button_press.h"

void setUp(void) {}
void tearDown(void) {}

static const PressSetup PWR = { true, false, true, false };     // the AMOLED 2.16's PWR by default
static const PressSetup STEPPING = { true, false, true, true };
static const PressSetup HOLDS = { false, true, false, false };

static PressEvent press(ButtonPress* b, uint32_t t, const PressSetup& s = PWR) {
    return button_press_step(b, s, { true, false, true, false }, t);   // both edges come at the release
}
static PressEvent wait(ButtonPress* b, uint32_t t, const PressSetup& s = PWR, bool down = false) {
    return button_press_step(b, s, { false, false, false, down }, t);
}
static PressEvent hold(ButtonPress* b, uint32_t t, const PressSetup& s = PWR) {
    return button_press_step(b, s, { false, true, false, true }, t);
}
static PressEvent let_go(ButtonPress* b, uint32_t t, const PressSetup& s = PWR) {
    return button_press_step(b, s, { false, false, true, false }, t);
}

static void test_a_slow_second_press_still_counts(void) {
    ButtonPress b = {};
    press(&b, 1000);
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 1000 + PRESS_DOUBLE_MS + 100, PWR, true));
    TEST_ASSERT_EQUAL(PRESS_TWO, press(&b, 1600));
}

static void test_a_press_is_at_once_without_a_double_press(void) {
    ButtonPress b = {};
    TEST_ASSERT_EQUAL(PRESS_ONE, press(&b, 1000, HOLDS));
    TEST_ASSERT_EQUAL(PRESS_ONE, press(&b, 1100, HOLDS));
}

static void test_a_hold_with_an_action_runs_once(void) {
    ButtonPress b = {};
    TEST_ASSERT_EQUAL(PRESS_HELD, hold(&b, 1000, HOLDS));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 9000, HOLDS, true));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, let_go(&b, 9100, HOLDS));
    // Nothing set: nothing happens, now or later.
    const PressSetup none = { true, false, false, false };
    TEST_ASSERT_EQUAL(PRESS_NOTHING, hold(&b, 10000, none));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, let_go(&b, 11000, none));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 20000, none));
}

static void test_one_press_waits_for_a_second(void) {
    ButtonPress b = {};
    TEST_ASSERT_EQUAL(PRESS_NOTHING, press(&b, 1000));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 1000 + PRESS_DOUBLE_MS - 1));
    TEST_ASSERT_EQUAL(PRESS_ONE, wait(&b, 1000 + PRESS_DOUBLE_MS));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 9000));
}

static void test_two_presses(void) {
    ButtonPress b = {};
    press(&b, 1000);
    TEST_ASSERT_EQUAL(PRESS_TWO, press(&b, 1200));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 5000));
}

static void test_fast_presses_step_while_the_bar_is_up(void) {
    ButtonPress b = {};
    for (uint32_t t = 1000; t < 2000; t += 150) TEST_ASSERT_EQUAL(PRESS_ONE, press(&b, t, STEPPING));
}

static void test_a_hold_counts_down_and_switches_off_on_release(void) {
    ButtonPress b = {};
    TEST_ASSERT_EQUAL(PRESS_COUNTING, hold(&b, 1000));
    TEST_ASSERT_EQUAL_INT(3, button_press_secs_left(&b, 1000));
    TEST_ASSERT_EQUAL_INT(2, button_press_secs_left(&b, 2000));
    TEST_ASSERT_EQUAL_INT(1, button_press_secs_left(&b, 3999));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 3999));
    TEST_ASSERT_EQUAL(PRESS_COUNTED, wait(&b, 4000));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 4500));
    TEST_ASSERT_EQUAL(PRESS_OFF, let_go(&b, 4600));
}

static void test_still_held_switches_off_anyway(void) {
    ButtonPress b = {};
    hold(&b, 1000);
    wait(&b, 4000);
    TEST_ASSERT_EQUAL(PRESS_OFF, wait(&b, 4000 + PRESS_LET_GO_MS));
}

static void test_letting_go_early_cancels(void) {
    ButtonPress b = {};
    hold(&b, 1000);
    TEST_ASSERT_EQUAL(PRESS_CANCELLED, let_go(&b, 3900));
    TEST_ASSERT_EQUAL(PRESS_NOTHING, wait(&b, 9000));
}

static void test_a_press_then_a_hold_is_a_hold(void) {
    ButtonPress b = {};
    press(&b, UINT32_MAX - 100);   // across the millis() wrap
    TEST_ASSERT_EQUAL(PRESS_COUNTING, hold(&b, 50));
    TEST_ASSERT_EQUAL(PRESS_CANCELLED, let_go(&b, 500));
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
    RUN_TEST(test_a_slow_second_press_still_counts);
    RUN_TEST(test_a_press_is_at_once_without_a_double_press);
    RUN_TEST(test_a_hold_with_an_action_runs_once);
    RUN_TEST(test_levels);
    return UNITY_END();
}
