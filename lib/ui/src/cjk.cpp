#include "cjk.h"
#include <map>

extern "C" {
extern const unsigned char font_cjk_700[];
extern const size_t font_cjk_700_size;
}

namespace ui {

lv_font_t *cjk_font_create(int px, size_t cache) {
    return lv_tiny_ttf_create_data_ex(font_cjk_700, font_cjk_700_size, px, LV_FONT_KERNING_NONE, cache);
}

const lv_font_t *with_cjk(const lv_font_t *f, int px) {
    static std::map<int, lv_font_t *> shared;
    if (!f) return f;
    lv_font_t *&c = shared[px];
    if (!c) c = cjk_font_create(px, 64);
    const_cast<lv_font_t *>(f)->fallback = c;
    return f;
}

}  // namespace ui
