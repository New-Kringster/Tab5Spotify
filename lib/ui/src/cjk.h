#pragma once
// Korean and Japanese for every font. The UI's TTFs are Latin only, so each tiny_ttf font gets a
// fallback at its size made from cjk_700.ttf (Noto Sans KR and JP, bold, subset: KS X 1001 Hangul,
// kana, JIS X 0208 kanji; assets/fonts/cjk_700.LICENSE.txt). LVGL looks a glyph up in a font,
// then in its fallback.
#include "lvgl.h"
#include <cstddef>

namespace ui {
// A new CJK font at px; the caller destroys it (lv_tiny_ttf_destroy) after any font using it.
lv_font_t *cjk_font_create(int px, size_t cache);
// f, with a CJK fallback at px shared by every font of that size and kept for good: for fonts made
// once (the theme's, the Spotify card's). Returns f.
const lv_font_t *with_cjk(const lv_font_t *f, int px);
}  // namespace ui
