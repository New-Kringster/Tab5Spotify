#include "big.h"

#ifdef HOST_BUILD
namespace ui {
bool big_init(void *, size_t) { return false; }
bool big_active() { return false; }
void *big_malloc(size_t, size_t) { return nullptr; }
bool big_free(void *) { return false; }
size_t big_capacity() { return 0; }
size_t big_free_bytes() { return 0; }
size_t big_largest() { return 0; }
uint32_t big_blocks() { return 0; }
uint32_t big_spills() { return 0; }
}
#else
#include <multi_heap.h>

namespace ui {
namespace {
multi_heap_handle_t g_heap = nullptr;
uintptr_t g_lo = 0, g_hi = 0;
size_t g_cap = 0;
uint32_t g_blocks = 0, g_spills = 0;
}

bool big_init(void *region, size_t bytes) {
    if (g_heap || !region) return false;
    g_heap = multi_heap_register(region, bytes);
    if (!g_heap) return false;
    g_lo = (uintptr_t)region, g_hi = g_lo + bytes;
    g_cap = multi_heap_free_size(g_heap);
    return true;
}
bool big_active() { return g_heap != nullptr; }
void *big_malloc(size_t n, size_t align) {
    if (!g_heap) return nullptr;
    void *p = align > 4 ? multi_heap_aligned_alloc(g_heap, n, align) : multi_heap_malloc(g_heap, n);
    if (p) g_blocks++;
    else g_spills++;
    return p;
}
bool big_free(void *p) {
    if (!g_heap || (uintptr_t)p < g_lo || (uintptr_t)p >= g_hi) return false;
    multi_heap_free(g_heap, p);   // aligned blocks too (multi_heap_aligned_free is the same call)
    g_blocks--;
    return true;
}
size_t big_capacity() { return g_cap; }
size_t big_free_bytes() { return g_heap ? multi_heap_free_size(g_heap) : 0; }
size_t big_largest() {   // a walk of the region's blocks (a few hundred while the lyrics run)
    if (!g_heap) return 0;
    multi_heap_info_t i;
    multi_heap_get_info(g_heap, &i);
    return i.largest_free_block;
}
uint32_t big_blocks() { return g_blocks; }
uint32_t big_spills() { return g_spills; }
}
#endif
