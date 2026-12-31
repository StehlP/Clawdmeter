#pragma once
#include <math.h>

// The brightness and the sounds' volume, in percent. Pure (test_levels).
#define LEVEL_STEP     10
#define BRIGHTNESS_MIN 5     // the slider's low end: dim, still readable
#define VOLUME_MIN     10

// The next step up in tens: 10, 20 … 100, then 10 again.
inline int level_step_up(int pct) { return pct >= 100 ? LEVEL_STEP : (pct / LEVEL_STEP + 1) * LEVEL_STEP; }

// The next step down in tens: 100, 90 … 10, then 100 again.
inline int level_step_down(int pct) {
    return pct <= LEVEL_STEP ? 100 : ((pct + LEVEL_STEP - 1) / LEVEL_STEP - 1) * LEVEL_STEP;
}

inline int level_clamp(int pct, int min) { return pct < min ? min : pct > 100 ? 100 : pct; }

// How far below the board's own level (100 %) a volume plays: about half as
// loud at 50 %, -25 dB at 10 %.
inline float volume_db(int pct) { return 25.0f * log10f((float)level_clamp(pct, VOLUME_MIN) / 100.0f); }

// The ES8311's volume (0..100, 1.28 dB a step) for `pct` of the board's.
inline int volume_codec(int board, int pct) {
    const int v = board + (int)lroundf(volume_db(pct) / 1.28f);
    return v < 0 ? 0 : v;
}
