// LVGL's allocator on the Tab5 (lv_conf.h selects LV_STDLIB_CUSTOM on ESP). Small allocations come
// from internal RAM up to a budget, everything else from PSRAM. With all of LVGL's small
// allocations in internal RAM (the C library default), the deck took ~165 KB of it and esp_hosted
// starved: the C6 stopped passing traffic within 0-95 s of joining (M2). An A/B on the device (swipe
// fps with a budget of 0, 64 KB and unlimited, `ui lvint=N` + `ui rebuild`) showed no fps
// difference, so the budget is 0: everything in PSRAM. The hook stays for experiments.
#include "lvgl.h"
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <string.h>

size_t lvIntBudget = 0;   // bytes of internal RAM LVGL may hold (ui lvint=N changes it)
size_t lvIntMax = 256;            // only allocations up to this size are candidates
size_t lvIntUsed = 0, lvIntPeak = 0;

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}
lv_mem_pool_t lv_mem_add_pool(void* mem, size_t bytes) { (void)mem; (void)bytes; return NULL; }
void lv_mem_remove_pool(lv_mem_pool_t pool) { (void)pool; }

void* lv_malloc_core(size_t n) {
  if (n <= lvIntMax && lvIntUsed + n <= lvIntBudget) {
    void* p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p) {
      lvIntUsed += heap_caps_get_allocated_size(p);
      if (lvIntUsed > lvIntPeak) lvIntPeak = lvIntUsed;
      return p;
    }
  }
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
void lv_free_core(void* p) {
  if (!p) return;
  if (!esp_ptr_external_ram(p)) lvIntUsed -= heap_caps_get_allocated_size(p);
  heap_caps_free(p);
}
void* lv_realloc_core(void* p, size_t n) {
  if (!p) return lv_malloc_core(n);
  if (!n) { lv_free_core(p); return NULL; }
  size_t old = heap_caps_get_allocated_size(p);
  void* q = lv_malloc_core(n);
  if (!q) return NULL;
  memcpy(q, p, old < n ? old : n);
  lv_free_core(p);
  return q;
}
void lv_mem_monitor_core(lv_mem_monitor_t* mon) { (void)mon; }
lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }
