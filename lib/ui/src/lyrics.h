// Word-by-word lyrics as kinetic type (docs/SPOTIFY.md). One full-screen LVGL object draws a
// scene that a style builds from the song and the playback position: words are A8 masks
// rendered once from TTF fonts (plus two blurred, low-resolution copies for blur in and out,
// drawn scaled up), placed with a transform, and only the areas that changed are redrawn.
//
// Styles, one picked per song from its id (ly_style_for), cycled by a tap:
//   Classic  Spotify's lyrics view: lines on the cover's colour, the line being sung lit word by word
//   Bloom    giant white words that blur in and scale down with a strong ease, then blur away
//   Paper    one huge condensed word at a time on riso paper, the colour flipping every word
//   Brutal   giant lowercase words slamming in, cropped at the edges, a block on the word sung, and a
//            camera: it closes in on held words, follows some lines word to word, and turns a quarter
//            with a line that turns a corner
//   Soft     pastel sky, rounded type rising softly, a brush swash under the line's last word
//   Marker   hand lettering on white paper, each word written on left to right
//   Mix      the others mashed into one: each word in another style's face and entrance, a block
//            on the word sung
// Words sung long (held) are emphasised in every style: bigger, closer, slower or glowing.
#pragma once
#include "lvgl.h"
#include <cstdint>
#include <string>
#include <vector>

namespace ui {

// bg: sung by the background singers, at once with the lead (in brackets in the lyrics; the
// brackets are dropped). join: no space before it (one unit of a CJK run; see lyrics_set).
struct LyWord { std::string text; int32_t ms = 0; bool bg = false, join = false; };
// bgs: 0 no background words, 1 some (set apart from the lead), 2 all (lyrics_set works it out).
struct LyLine { int32_t ms = 0, end = 0; std::string text; std::vector<LyWord> words; uint8_t bgs = 0; };
struct Song {
    std::string id;
    std::string state = "none";   // synced | plain | none | instrumental | loading | error
    bool word_sync = false;       // word times from LRCLIB rather than estimated
    int32_t dur = 0;              // track length (from the sp message): scrolls plain lyrics
    std::vector<LyLine> lines;
};
// The companion's {"t":"lyr",...} message. False on bad JSON.
bool parse_lyr(const char *json, size_t n, Song &out);

enum class LyStyle : uint8_t { Classic, Bloom, Paper, Brutal, Soft, Marker, Mix };
constexpr int LY_STYLES = 7;
const char *ly_style_name(LyStyle s);
LyStyle ly_style_for(const std::string &track_id);

// The cover's most vivid common colour, from RGB565 pixels (any size; sampled).
lv_color_t ly_cover_colour(const uint16_t *px, int w, int h);
void ly_force_full(bool on);   // debug: every tick redraws the whole view (measuring a full frame)
void ly_release();   // drop every cached mask (no lyrics object may exist: they point at them)
void ly_totals(uint64_t t[7]);   // running totals since boot (us): lyrics_tick, drawing, mask making, drawing's background, plain and
                                 // transformed parts, and the styles' scene building (inside lyrics_tick)
float ly_contrast(lv_color_t a, lv_color_t b);
std::string ly_blitbench();   // debug: ns per drawn pixel by blit path (JSON)   // WCAG 2 contrast ratio, 1..21

lv_obj_t *lyrics_create(lv_obj_t *parent);    // fills the parent
void lyrics_set(lv_obj_t *o, const Song &song, LyStyle style, lv_color_t cover);
void lyrics_set_style(lv_obj_t *o, LyStyle style);
void lyrics_set_cover(lv_obj_t *o, lv_color_t cover);   // the cover's colour arrived or changed
LyStyle lyrics_style(lv_obj_t *o);
// Call every frame with the playback position: builds the scene and invalidates what changed.
void lyrics_tick(lv_obj_t *o, int32_t pos_ms);
// Masks rendered this tick and the cache size, for logs.
// masks_made, make_us: this tick. The rest: the last frame drawn (all its bands): time in the
// background, in plain and in scaled or rotated images; and how many bands.
struct LyStats { uint32_t masks_made, items, cache_kb, make_us; uint32_t draw_us = 0, bg_us = 0, plain_us = 0, tf_us = 0, bands = 0; uint32_t fails = 0, fails_total = 0, fail_makes = 0; };
LyStats lyrics_stats(lv_obj_t *o);

}  // namespace ui
