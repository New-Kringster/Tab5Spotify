// The screen and touch for LVGL: LVGL renders landscape RGB565 bands; the P4's PPA turns each into
// the panel's portrait framebuffer while LVGL renders the next band. A band the PPA cannot take is
// copied by the CPU instead.
#pragma once
#include <Arduino.h>
#include "lvgl.h"

namespace display {

constexpr int W = 1280, H = 720;

// LVGL, the display and the touch input. Call from the UI task, before any LVGL object exists.
void begin();
// A scripted touch (console `tap` / `swipe`): from (x0, y0) to (x1, y1) over ms.
void inject(int x0, int y0, int x1, int y1, uint32_t ms);
bool touching();            // a finger (or a script) is down
uint32_t lastTouchMs();
// Frames drawn and their render time since the last call, for `status`.
struct Window { uint32_t frames, frame_us, frame_max_us, ppa_timeouts, cpu_bands; };
Window takeWindow();
const char* note();         // how the flush is set up (logged at boot)
// The framebuffer as landscape RGB565 rows, one row per call (`shot`): false past the last row.
bool readRow(int y, uint16_t* out);

}  // namespace display
