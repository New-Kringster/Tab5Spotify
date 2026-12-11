// From the Tab5 deck's UI flush (and before it DSH_pet_code's gfx.cpp). Measured there: a full
// 1280x720 frame takes ~29 ms through the PPA against ~47 ms for the CPU path.
#include "display.h"
#include "console.h"
#include <M5Unified.h>
#include <lgfx/v1/platforms/esp32p4/Panel_DSI.hpp>
#include <driver/ppa.h>
#include <esp_cache.h>

namespace display {

static constexpr int LINES = 48;   // the draw buffer: 1280 x 48 x 2 = 120 KB of internal RAM, two halves
static lv_display_t* disp = nullptr;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static Window win = {};
static uint32_t frameStart = 0;
static char flushNote[120] = "not set up";

// ---------- the PPA flush ----------
// The rotation, mirroring and byte order that put a landscape band where it belongs in the
// portrait framebuffer are found at boot by trying each on a test pattern and reading it back.
static uint8_t* fb = nullptr; static size_t fbSize = 0; static int PWp = 0, PHp = 0;
static ppa_srm_color_mode_t fbCm = PPA_SRM_COLOR_MODE_RGB565;
static ppa_client_handle_t srm = nullptr;
struct Cal { ppa_srm_rotation_angle_t angle; int form; bool mx, my, swap, rs; };
static Cal put = {};
static bool ppaOk = false;
static uint8_t* bufA = nullptr; static size_t bufBytes = 0;

static void phys(int form, int x, int y, int w, int h, int& ox, int& oy) {
  switch (form) {
    case 0: ox = y; oy = W - (x + w); break;
    case 1: ox = H - (y + h); oy = x; break;
    case 2: ox = x; oy = y; break;
    default: ox = W - (x + w); oy = H - (y + h); break;
  }
}

// The PPA's rotated copies jam on some band shapes: the copy never finishes and the engine stays
// stuck until a reboot (about 1 in 75 random bands; thin last units, or a width of 16n+1). Bands of
// whole 16 px units never did in 200 000 tries, so LVGL's areas are rounded out to that grid
// (onInvalidate) and a band still off it is copied by the CPU.
static constexpr int GRID = 16;
static inline bool onGrid(const lv_area_t* a) { return ((a->x1 | a->y1 | (a->x2 + 1) | (a->y2 + 1)) & (GRID - 1)) == 0; }

// In flight: bands handed to the PPA less those it finished. LVGL's own wait (`while flushing`)
// would spin forever if a completion never came, so the wait is a semaphore with a timeout.
static SemaphoreHandle_t ppaSem = nullptr;
static volatile uint32_t submits = 0, dones = 0, timeouts = 0, cpuBands = 0;
static inline bool busy() { return (int32_t)(submits - dones) > 0; }
static bool IRAM_ATTR onPpaDone(ppa_client_handle_t, ppa_event_data_t*, void* user) {
  // LVGL's flag first, the count after: the UI task leaves flushWait on the count, and LVGL then
  // marks the next band as flushing; clearing the flag after that would mark that band finished.
  if (user) lv_display_flush_ready((lv_display_t*)user);
  __sync_synchronize();
  dones++;
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(ppaSem, &woken);
  return woken == pdTRUE;
}
static void flushWait(lv_display_t*) {
  uint32_t t0 = millis();
  while (busy()) {
    if (!xSemaphoreTake(ppaSem, pdMS_TO_TICKS(20)) && busy() && millis() - t0 > 200) {
      timeouts++; dones = submits;
      console::logf("display: a PPA copy never finished; the CPU copies from now on");
      ppaOk = false;
      break;
    }
  }
}
static bool ppaPut(const Cal& c, const uint16_t* px, int w, int h, int dx, int dy, bool async) {
  int ox, oy; phys(c.form, dx, dy, w, h, ox, oy);
  ppa_srm_oper_config_t op = {};
  op.in.buffer = px; op.in.pic_w = w; op.in.pic_h = h; op.in.block_w = w; op.in.block_h = h; op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  op.out.buffer = fb; op.out.buffer_size = fbSize; op.out.pic_w = PWp; op.out.pic_h = PHp;
  op.out.block_offset_x = ox; op.out.block_offset_y = oy; op.out.srm_cm = fbCm;
  op.rotation_angle = c.angle; op.scale_x = 1; op.scale_y = 1; op.mirror_x = c.mx; op.mirror_y = c.my;
  op.byte_swap = c.swap; op.rgb_swap = c.rs;
  op.mode = async ? PPA_TRANS_MODE_NON_BLOCKING : PPA_TRANS_MODE_BLOCKING; op.user_data = async ? disp : nullptr;
  return ppa_do_scale_rotate_mirror(srm, &op) == ESP_OK;
}
static bool ppaCalibrate(char* why, size_t whyLen) {
  auto* panel = M5.Display.getPanel();
  auto* bus = panel ? panel->getBus() : nullptr;
  if (!bus || bus->busType() != lgfx::bus_type_t::bus_dsi) { snprintf(why, whyLen, "not a DSI panel"); return false; }
  auto* dsi = static_cast<lgfx::Panel_DSI*>(panel);
  fb = (uint8_t*)dsi->config_detail().buffer; PWp = dsi->config().panel_width; PHp = dsi->config().panel_height;
  int depth = M5.Display.getColorDepth() & lgfx::color_depth_t::bit_mask;
  if (!fb || (depth != 16 && depth != 24)) { snprintf(why, whyLen, "framebuffer depth %d", depth); return false; }
  fbCm = depth == 24 ? PPA_SRM_COLOR_MODE_RGB888 : PPA_SRM_COLOR_MODE_RGB565;
  fbSize = ((size_t)PWp * PHp * depth / 8 + 255) / 256 * 256;
  ppa_client_config_t cc = {}; cc.oper_type = PPA_OPERATION_SRM; cc.max_pending_trans_num = 1; cc.data_burst_length = PPA_DATA_BURST_LENGTH_128;
  if (ppa_register_client(&cc, &srm) != ESP_OK) { snprintf(why, whyLen, "PPA client refused"); return false; }
  auto& D = M5.Display;
  const int PX = 200, PY = 100;
  D.fillRect(PX + 100, PY, 8, 1, TFT_RED); uint16_t refR = D.readPixel(PX + 100, PY);
  D.fillRect(PX + 100, PY, 8, 1, TFT_GREEN); uint16_t refG = D.readPixel(PX + 100, PY);
  D.fillRect(PX + 100, PY, 8, 1, TFT_BLUE); uint16_t refB = D.readPixel(PX + 100, PY);
  uint16_t* t = (uint16_t*)heap_caps_aligned_calloc(128, 1, 32 * 16 * 2, MALLOC_CAP_SPIRAM);
  for (int i = 0; i < 32 * 16; i++) t[i] = 0x001F;
  t[2 * 32 + 3] = 0xF800; t[10 * 32 + 20] = 0x07E0;
  auto seen = [&]() { return D.readPixel(PX + 3, PY + 2) == refR && D.readPixel(PX + 20, PY + 10) == refG && D.readPixel(PX + 30, PY + 14) == refB && D.readPixel(PX, PY) == refB; };
  const ppa_srm_rotation_angle_t angles[] = { PPA_SRM_ROTATION_ANGLE_90, PPA_SRM_ROTATION_ANGLE_270, PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_180 };
  bool portrait = PWp == H && PHp == W, ok = false;
  for (int f = portrait ? 0 : 2; f < (portrait ? 2 : 4) && !ok; f++)
    for (auto a : angles) {
      for (int m = 0; m < 16 && !ok; m++) {
        Cal c = { a, f, (m & 1) != 0, (m & 2) != 0, (m & 4) != 0, (m & 8) != 0 };
        if (fbCm == PPA_SRM_COLOR_MODE_RGB888 && c.swap) continue;
        D.fillRect(PX - 4, PY - 4, 48, 30, TFT_BLACK);
        if (ppaPut(c, t, 32, 16, PX, PY, false) && seen()) { put = c; ok = true; }
      }
      if (ok) break;
    }
  heap_caps_free(t);
  D.fillRect(PX - 4, PY - 4, 48, 30, TFT_BLACK);
  // The completion callback goes on only now: the calibration's blocking copies would each have
  // counted as a finished band, and one too many lets LVGL hand over a band while the PPA still
  // holds the last (the driver refuses it, and that band is never drawn).
  ppa_event_callbacks_t cbs = {}; cbs.on_trans_done = onPpaDone;
  if (ok && ppa_client_register_event_callbacks(srm, &cbs) != ESP_OK) { snprintf(why, whyLen, "PPA callback refused"); return false; }
  submits = dones = 0;
  snprintf(why, whyLen, ok ? "PPA, fb %dx%d %d-bit, angle %d form %d" : "no PPA rotation matched (fb %dx%d %d-bit)", PWp, PHp, depth, (int)put.angle, put.form);
  return ok;
}

// ---------- the CPU path: landscape (x, y) lands at portrait (y, W-1-x) ----------
static uint16_t* fb16 = nullptr; static bool fastOk = false;
static bool fastInit() {
  auto* panel = M5.Display.getPanel();
  auto* bus = panel ? panel->getBus() : nullptr;
  if (!bus || bus->busType() != lgfx::bus_type_t::bus_dsi) return false;
  auto* dsi = static_cast<lgfx::Panel_DSI*>(panel);
  int pw = dsi->config().panel_width, ph = dsi->config().panel_height;
  int depth = M5.Display.getColorDepth() & lgfx::color_depth_t::bit_mask;
  fb16 = (uint16_t*)dsi->config_detail().buffer;
  if (!fb16 || pw != H || ph != W || depth != 16) return false;
  struct P { int x, y; uint16_t c; } pts[] = { {100, 10, 0xF81F}, {1200, 700, 0x07E0}, {5, 600, 0x001F} };
  for (auto& p : pts) {
    M5.Display.drawPixel(p.x, p.y, p.c);
    if (fb16[(size_t)(W - 1 - p.x) * H + p.y] != p.c) return false;
  }
  return true;
}
static int dirtyX1 = W, dirtyX2 = -1;   // landscape columns written since the last writeback
static void fastPut(const uint16_t* src, int x1, int y1, int w, int h) {
  for (int x = 0; x < w; x++) {
    uint16_t* d = fb16 + (size_t)(W - 1 - (x1 + x)) * H + y1;
    const uint16_t* s = src + x;
    int y = 0;
    for (; y + 4 <= h; y += 4) { d[y] = s[0]; d[y + 1] = s[w]; d[y + 2] = s[2 * w]; d[y + 3] = s[3 * w]; s += 4 * w; }
    for (; y < h; y++) { d[y] = *s; s += w; }
  }
  if (x1 < dirtyX1) dirtyX1 = x1;
  if (x1 + w - 1 > dirtyX2) dirtyX2 = x1 + w - 1;
}
// The panel scans the framebuffer from PSRAM: write the touched rows out of the cache, and drop
// them too, since the PPA may write those rows next (a stale clean line that a later CPU store
// dirties would write old pixels back over the PPA's).
static void fastWriteBack() {
  if (dirtyX2 < dirtyX1) return;
  uintptr_t a = (uintptr_t)(fb16 + (size_t)(W - 1 - dirtyX2) * H) & ~(uintptr_t)127;
  uintptr_t e = ((uintptr_t)(fb16 + (size_t)(W - dirtyX1) * H) + 127) & ~(uintptr_t)127;
  esp_cache_msync((void*)a, e - a, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
  dirtyX1 = W; dirtyX2 = -1;
}

static void frameDone() {
  uint32_t ft = micros() - frameStart;
  portENTER_CRITICAL(&mux);
  win.frames++; win.frame_us += ft; if (ft > win.frame_max_us) win.frame_max_us = ft;
  portEXIT_CRITICAL(&mux);
}

static void flushCb(lv_display_t* d, const lv_area_t* a, uint8_t* px) {
  const int w = a->x2 - a->x1 + 1, h = a->y2 - a->y1 + 1;
  const bool last = lv_display_flush_is_last(d);
  bool ok = false;
  if (ppaOk && onGrid(a)) {
    for (int tries = 0; tries < 3 && !ok && ppaOk; tries++) {
      if (tries) { flushWait(d); if (!busy()) vTaskDelay(1); }   // the driver still holds the last band
      submits++;
      ok = ppaPut(put, (const uint16_t*)px, w, h, a->x1, a->y1, true);
      if (!ok) submits--;
    }
  }
  if (!ok) {   // off the grid, refused, or no PPA: the CPU copies the band, late rather than missing
    flushWait(d);
    cpuBands++;
    if (fastOk) { fastPut((const uint16_t*)px, a->x1, a->y1, w, h); fastWriteBack(); }
    else M5.Display.pushImage(a->x1, a->y1, w, h, (const uint16_t*)px);
  }
  if (last) frameDone();
  if (!ok) lv_display_flush_ready(d);
}
static void onRender(lv_event_t*) { frameStart = micros(); }
// LVGL rounds every invalidated area with this, and its band height too, so the PPA gets only
// whole 16 px units (1280 x 720 is 80 x 45 of them).
static void onInvalidate(lv_event_t* e) {
  if (!ppaOk) return;
  lv_area_t* a = lv_event_get_invalidated_area(e);
  a->x1 &= ~(GRID - 1); a->y1 &= ~(GRID - 1);
  a->x2 |= GRID - 1; a->y2 |= GRID - 1;
}

// ---------- touch: the panel, or a script from the console ----------
struct Script { volatile bool on = false; uint32_t t0 = 0, dur = 0; int x0 = 0, y0 = 0, x1 = 0, y1 = 0; };
static Script script;
static volatile bool down = false;
static volatile uint32_t lastTouch = 0;
static lv_point_t lastPt = {0, 0};

static void readTouch(lv_indev_t*, lv_indev_data_t* d) {
  const uint32_t now = millis();
  bool pressed; int x, y;
  if (script.on) {
    uint32_t e = now - script.t0;
    if (e >= script.dur) { script.on = false; pressed = false; x = script.x1; y = script.y1; }
    else { pressed = true; x = script.x0 + (script.x1 - script.x0) * (int)e / (int)script.dur; y = script.y0 + (script.y1 - script.y0) * (int)e / (int)script.dur; }
  } else {
    M5.update();
    auto t = M5.Touch.getDetail();
    pressed = t.isPressed(); x = t.x; y = t.y;
  }
  if (pressed) lastPt = { (int32_t)x, (int32_t)y }, lastTouch = now;
  down = pressed;
  d->point = lastPt;
  d->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void inject(int x0, int y0, int x1, int y1, uint32_t ms) {
  script.x0 = x0, script.y0 = y0, script.x1 = x1, script.y1 = y1;
  script.dur = ms ? ms : 1;
  script.t0 = millis();
  script.on = true;
}
bool touching() { return down || script.on; }
uint32_t lastTouchMs() { return lastTouch; }

Window takeWindow() {
  portENTER_CRITICAL(&mux);
  Window w = win; win = {};
  portEXIT_CRITICAL(&mux);
  w.ppa_timeouts = timeouts; w.cpu_bands = cpuBands;
  return w;
}
const char* note() { return flushNote; }

static bool synced = false;
bool readRow(int y, uint16_t* out) {
  if (!fb16 || y < 0 || y >= H) return false;
  // Landscape row y is portrait column y: one pixel from each portrait row, through the cache
  // (dropped first, since the PPA writes behind it).
  if (y == 0 || !synced) {
    esp_cache_msync(fb16, (size_t)W * H * 2, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
    synced = true;
  }
  for (int x = 0; x < W; x++) out[x] = fb16[(size_t)(W - 1 - x) * H + y];
  if (y == H - 1) {   // drop the lines again: a CPU band stored into one later would write it back stale
    esp_cache_msync(fb16, (size_t)W * H * 2, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
    synced = false;
  }
  return true;
}

void begin() {
  ppaSem = xSemaphoreCreateBinary();
  M5.Display.setRotation(3);       // landscape; touch coordinates follow it
  M5.Display.setSwapBytes(true);   // LVGL's RGB565 is little-endian
  lv_init();
  lv_tick_set_cb([]() -> uint32_t { return millis(); });
  disp = lv_display_create(W, H);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
  bufBytes = W * LINES * 2;
  bufA = (uint8_t*)heap_caps_aligned_alloc(128, bufBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const bool internal = bufA != nullptr;
  if (!bufA) bufA = (uint8_t*)heap_caps_aligned_alloc(128, bufBytes, MALLOC_CAP_SPIRAM);
  char why[96];
  ppaOk = ppaCalibrate(why, sizeof why);
  fastOk = fastInit();
  // With the PPA, LVGL renders into one half while the PPA copies the other.
  if (ppaOk) lv_display_set_buffers(disp, bufA, bufA + bufBytes / 2, bufBytes / 2, LV_DISPLAY_RENDER_MODE_PARTIAL);
  else lv_display_set_buffers(disp, bufA, nullptr, bufBytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp, flushCb);
  lv_display_set_flush_wait_cb(disp, flushWait);
  lv_display_add_event_cb(disp, onRender, LV_EVENT_RENDER_START, nullptr);
  lv_display_add_event_cb(disp, onInvalidate, LV_EVENT_INVALIDATE_AREA, nullptr);
  lv_timer_set_period(lv_display_get_refr_timer(disp), 10);
  lv_indev_t* touch = lv_indev_create();
  lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(touch, readTouch);
  lv_timer_set_period(lv_indev_get_read_timer(touch), 10);
  // M5GFX drew the calibration through the cache; the PPA writes behind it from now on.
  if (fb16) esp_cache_msync(fb16, (size_t)W * H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
  snprintf(flushNote, sizeof flushNote, "%s; CPU path %s; draw buffer %s", why, fastOk ? "ready" : "M5GFX", internal ? "internal" : "PSRAM");
}

}  // namespace display
