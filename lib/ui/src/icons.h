// Lucide icon font lookup: icon name (as in lucide.dev) -> codepoint.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { const char *name; uint32_t cp; } ui_icon_t;
extern const ui_icon_t ui_icons[];
extern const unsigned ui_icon_count;
#ifdef __cplusplus
}
#endif
