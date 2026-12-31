// printer: the app's printer message, the camera's strips and the swipe.
//   pio test -d firmware -e native -f test_printer
#include <unity.h>
#include <string.h>
#include <vector>
#include "printer.h"

void setUp(void) {}
void tearDown(void) {}

static void test_state(void) {
    PrinterState s = {};
    TEST_ASSERT_TRUE(printer_parse("{\"on\":1,\"st\":3,\"pc\":62,\"rm\":84,\"en\":\"16:20\",\"la\":264,\"lt\":425,"
                                   "\"nz\":220,\"bd\":55,\"fi\":\"part\"}", &s));
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL(PRN_RUNNING, s.stage);
    TEST_ASSERT_EQUAL(62, s.pct);
    TEST_ASSERT_EQUAL(425, s.layers);
    TEST_ASSERT_EQUAL(55, s.bed);
    TEST_ASSERT_EQUAL_STRING("part", s.file);
    char t[24];
    printer_time_left(s, t, sizeof(t));
    TEST_ASSERT_EQUAL_STRING("1h 24m left", t);
    // Anything else leaves what was known.
    TEST_ASSERT_FALSE(printer_parse("{\"s\":4}", &s));
    TEST_ASSERT_FALSE(printer_parse("nope", &s));
    TEST_ASSERT_EQUAL(62, s.pct);
}

static void test_unknown_is_never_zero(void) {
    PrinterState s = {};
    TEST_ASSERT_TRUE(printer_parse("{\"on\":1,\"st\":3}", &s));
    TEST_ASSERT_EQUAL(-1, s.pct);
    TEST_ASSERT_EQUAL(-1, s.layer);
    TEST_ASSERT_EQUAL(-1, s.nozzle);
    char t[24];
    printer_time_left(s, t, sizeof(t));
    TEST_ASSERT_EQUAL_STRING("--", t);
    TEST_ASSERT_TRUE(printer_parse("{\"on\":1,\"st\":99}", &s));
    TEST_ASSERT_EQUAL(PRN_IDLE, s.stage);
}

static std::vector<uint8_t> chunk(uint8_t frame, uint8_t strip, uint8_t strips, uint16_t at, uint16_t len, size_t n) {
    std::vector<uint8_t> c = { PRN_OP_CAMERA, frame, strip, strips, (uint8_t)at, (uint8_t)(at >> 8),
                               (uint8_t)len, (uint8_t)(len >> 8) };
    for (size_t i = 0; i < n; i++) c.push_back((uint8_t)(at + i));
    return c;
}

static uint8_t mem[CAM_SLOTS][CAM_STRIP_MAX];
static void feed(CamRx* rx, const std::vector<uint8_t>& c) { cam_rx_chunk(rx, c.data(), c.size()); }

static void test_strips_come_out_in_order(void) {
    CamRx rx;
    for (int i = 0; i < CAM_SLOTS; i++) rx.slot[i].buf = mem[i];
    feed(&rx, chunk(7, 0, 4, 0, 900, 500));
    TEST_ASSERT_NULL(cam_rx_ready(&rx));
    feed(&rx, chunk(7, 0, 4, 500, 900, 400));
    for (int i = 1; i < CAM_SLOTS; i++) feed(&rx, chunk(7, 1 | (i == 1 ? CAM_LAST : 0), 4, 0, 300, 300));
    feed(&rx, chunk(7, 2, 4, 0, 300, 300));   // no room for one more
    CamSlot* a = cam_rx_ready(&rx);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL(0, a->strip);
    TEST_ASSERT_EQUAL(900, a->len);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)899, a->buf[899]);
    cam_rx_free(a);
    CamSlot* b = cam_rx_ready(&rx);
    TEST_ASSERT_EQUAL(1, b->strip);
    TEST_ASSERT_TRUE(b->last);
    for (int i = 1; i < CAM_SLOTS; i++) {
        TEST_ASSERT_EQUAL(1, cam_rx_ready(&rx)->strip);
        cam_rx_free(cam_rx_ready(&rx));
    }
    TEST_ASSERT_NULL(cam_rx_ready(&rx));
}

static void test_a_lost_write_drops_the_strip(void) {
    CamRx rx;
    for (int i = 0; i < CAM_SLOTS; i++) rx.slot[i].buf = mem[i];
    feed(&rx, chunk(1, 0, 2, 0, 1000, 400));
    feed(&rx, chunk(1, 0, 2, 800, 1000, 200));   // 400..800 never came
    TEST_ASSERT_NULL(cam_rx_ready(&rx));
    feed(&rx, chunk(2, 0, 2, 0, 200, 200));      // the next one starts over
    TEST_ASSERT_NOT_NULL(cam_rx_ready(&rx));
    TEST_ASSERT_EQUAL(2, cam_rx_ready(&rx)->frame);
}

static void test_bad_writes_stay_out(void) {
    CamRx rx;
    feed(&rx, chunk(1, 0, 2, 0, 10, 10));        // no memory yet
    for (int i = 0; i < CAM_SLOTS; i++) rx.slot[i].buf = mem[i];
    feed(&rx, chunk(1, 0, 2, 0, CAM_STRIP_MAX + 1, 100));
    feed(&rx, chunk(1, 2, 2, 0, 10, 10));
    feed(&rx, chunk(1, 0, 0, 0, 10, 10));
    feed(&rx, chunk(1, 0, 2, 0, 10, 11));        // more than it said
    cam_rx_chunk(&rx, (const uint8_t*)"\x11\x01", 2);
    TEST_ASSERT_NULL(cam_rx_ready(&rx));
}

static void test_picture_size(void) {
    static const int PANELS[][2] = { { 480, 480 }, { 368, 448 }, { 320, 172 }, { 240, 240 }, { 135, 240 }, { 466, 466 },
                                     { 450, 600 } };
    for (const auto& p : PANELS) {
        int w, h;
        cam_size(p[0], p[1], &w, &h);
        TEST_ASSERT_EQUAL(0, h % 16);
        TEST_ASSERT_EQUAL(0, w % 2);
        TEST_ASSERT_TRUE(h >= 96 && h <= p[1] * 3 / 4 && w <= p[0]);
        TEST_ASSERT_TRUE((h + CAM_STRIP_H - 1) / CAM_STRIP_H <= CAM_STRIPS);
    }
}

static void test_swipe(void) {
    Swipe s;
    TEST_ASSERT_FALSE(swipe_step(&s, true, 300, 200, 480));
    TEST_ASSERT_FALSE(swipe_step(&s, true, 260, 205, 480));
    TEST_ASSERT_TRUE(swipe_step(&s, true, 200, 210, 480));
    TEST_ASSERT_FALSE(swipe_step(&s, true, 20, 210, 480));    // once per touch
    TEST_ASSERT_FALSE(swipe_step(&s, false, 0, 0, 480));
    TEST_ASSERT_FALSE(swipe_step(&s, true, 100, 100, 480));
    TEST_ASSERT_FALSE(swipe_step(&s, true, 190, 200, 480));   // mostly down
    TEST_ASSERT_FALSE(swipe_step(&s, false, 0, 0, 480));
    TEST_ASSERT_FALSE(swipe_step(&s, true, 100, 100, 480));
    TEST_ASSERT_TRUE(swipe_step(&s, true, 200, 100, 480));    // either way
    TEST_ASSERT_FALSE(swipe_tapped(s, false));
    swipe_step(&s, false, 0, 0, 480);
    TEST_ASSERT_FALSE(swipe_tapped(s, false));                // nothing was down
    swipe_step(&s, true, 100, 100, 480);
    swipe_step(&s, true, 110, 95, 480);
    TEST_ASSERT_FALSE(swipe_tapped(s, true));                 // still down
    TEST_ASSERT_TRUE(swipe_tapped(s, false));
    swipe_step(&s, true, 100, 160, 480);
    swipe_step(&s, true, 100, 100, 480);
    TEST_ASSERT_FALSE(swipe_tapped(s, false));                // it went somewhere and back
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_state);
    RUN_TEST(test_unknown_is_never_zero);
    RUN_TEST(test_strips_come_out_in_order);
    RUN_TEST(test_a_lost_write_drops_the_strip);
    RUN_TEST(test_bad_writes_stay_out);
    RUN_TEST(test_picture_size);
    RUN_TEST(test_swipe);
    return UNITY_END();
}
