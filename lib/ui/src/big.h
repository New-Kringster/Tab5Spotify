// One PSRAM region set aside at boot for the lyrics' mask cache. In the general heap its thousands
// of allocations, interleaved with everything else made while the lyrics ran, left the heap in
// pieces once they were freed (on the Tab5 no 1.8 MB block was left), so the cache lives here
// and frees all of it when the lyrics close (ly_release).
//
// One task uses it (the UI task). Without big_init (the host builds, or the region could not be had
// at boot) every call falls through: big_malloc returns nullptr and callers use the general heap.
#pragma once
#include <cstddef>
#include <cstdint>

namespace ui {
bool big_init(void *region, size_t bytes);
bool big_active();
void *big_malloc(size_t n, size_t align = 4);   // nullptr when inactive or full
bool big_free(void *p);                         // false: not from the region (free it yourself)
size_t big_capacity();                          // bytes free when empty
size_t big_free_bytes();
size_t big_largest();
uint32_t big_blocks();                          // allocations live in the region
uint32_t big_spills();                          // big_malloc calls that found no room
}
