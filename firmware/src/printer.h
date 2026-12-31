#pragma once
#include <stddef.h>
#include <stdint.h>
#include <atomic>

// A Bambu Lab printer on the computer's network, as the app follows it: its
// print and its camera's pictures. Two frames on the OTA characteristic
// (docs/protocol.md "Printer"), told apart from an update's by their first
// byte. Pure (no LVGL, no Bluetooth), tested by test_printer.

#define PRN_OP_STATE  0x10   // then JSON
#define PRN_OP_CAMERA 0x11   // then a CAM_HEADER and a piece of a strip
#define PRN_CAM_ACK   0x90   // the board's answer on TX: frame, strip

#define PRN_STATE_MAX 500

enum PrinterStage : uint8_t {
    PRN_OFF,        // the computer can't reach it
    PRN_IDLE,
    PRN_PREPARING,
    PRN_RUNNING,
    PRN_PAUSED,
    PRN_DONE,
    PRN_FAILED,
    PRN_STAGE_COUNT
};

struct PrinterState {
    bool    on;           // a printer is set in the app
    uint8_t stage;        // PrinterStage
    int16_t pct;          // -1 = unknown, here and below
    int32_t mins_left;
    int16_t layer, layers;
    int16_t nozzle, bed;  // degrees C
    char    ends[12];     // "16:20", the computer's own clock format
    char    file[48];
    char    note[48];     // why there is no printer, or no picture
};

// False (and `out` untouched) when it isn't this message.
bool printer_parse(const char* json, PrinterState* out);
const char* printer_stage_name(uint8_t stage);
// "1h 24m left", "8m left"; the stage's own words when there is no time to
// tell. Never a zero for a time that isn't known.
void printer_time_left(const PrinterState& s, char* out, size_t n);

// ---- Camera ----
// A picture comes as strips, each a JPEG of its own, so each is decoded
// between two passes of the loop. Only the strips that changed come; the top
// bit of the strip number marks the picture's last. A strip is cut into writes:
//   [op][frame][strip][strips][offset u16][length u16] then the bytes
#define CAM_HEADER    8
#define CAM_STRIP_H   48      // pixels; the last strip may be shorter
#define CAM_STRIPS    8
#define CAM_LAST      0x80
#define CAM_SLOTS     6       // strips the app may send ahead
#define CAM_STRIP_MAX 8192   // bytes

enum CamSlotState : uint8_t { CAM_FREE, CAM_FILLING, CAM_READY };

struct CamSlot {
    std::atomic<uint8_t> state{CAM_FREE};
    uint8_t  frame = 0, strip = 0, strips = 0;
    bool     last = false;      // of its picture
    uint16_t len = 0, got = 0;
    uint32_t order = 0;
    uint8_t* buf = nullptr;     // CAM_STRIP_MAX
};

// Filled by the Bluetooth task, emptied by the loop: `state` hands a slot
// over.
struct CamRx {
    CamSlot  slot[CAM_SLOTS];
    uint32_t order = 0;
};

void     cam_rx_chunk(CamRx* rx, const uint8_t* data, size_t n);   // Bluetooth task
CamSlot* cam_rx_ready(CamRx* rx);                                  // the older ready one, or null
void     cam_rx_free(CamSlot* s);

// The picture's size on a panel, the size the app is asked for: the full
// width, at most 4:3 and three quarters of the height, in whole JPEG blocks.
void cam_size(int panel_w, int panel_h, int* w, int* h);

// A finger that moved sideways far enough to mean it, once per touch.
struct Swipe {
    bool down = false, done = false, moved = false;   // moved: more than a tap does
    int  x0 = 0, y0 = 0;
};
bool swipe_step(Swipe* s, bool down, int x, int y, int panel_w);
// The finger is lifting and hardly moved: a tap at s->x0. Ask before swipe_step.
bool swipe_tapped(const Swipe& s, bool down);
