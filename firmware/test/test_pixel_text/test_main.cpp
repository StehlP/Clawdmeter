#include <unity.h>
#include <string.h>
#include "pixel_text.h"

void setUp(void) {}
void tearDown(void) {}

static void test_letters_are_as_wide_as_they_are(void) {
    uint8_t g[5];
    TEST_ASSERT_EQUAL(1, pixel_glyph('!', g));
    TEST_ASSERT_EQUAL(5, pixel_glyph('D', g));
    TEST_ASSERT_EQUAL(0, pixel_glyph(' ', g));
    TEST_ASSERT_EQUAL(5 * 4 + 1 + 4, pixel_text_width("Done!", 5));
}

static void test_wraps_between_words(void) {
    const char* s = "Permission needed!";
    PixelLines one = pixel_wrap(s, 200), two = pixel_wrap(s, 60), cut = pixel_wrap(s, 20);
    TEST_ASSERT_EQUAL(1, one.count);
    TEST_ASSERT_EQUAL(2, two.count);
    TEST_ASSERT_TRUE(one.whole && two.whole);
    TEST_ASSERT_EQUAL(10, two.len[0]);
    TEST_ASSERT_EQUAL_STRING("needed!", two.at[1]);
    TEST_ASSERT_FALSE(cut.whole);
}

static void test_more_words_than_two_lines(void) {
    TEST_ASSERT_FALSE(pixel_wrap("one two three four", 16).whole);
    TEST_ASSERT_EQUAL(0, pixel_wrap("  ", 16).count);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_letters_are_as_wide_as_they_are);
    RUN_TEST(test_wraps_between_words);
    RUN_TEST(test_more_words_than_two_lines);
    return UNITY_END();
}
