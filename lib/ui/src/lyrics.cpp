// Kinetic word-by-word lyrics (lyrics.h, docs/SPOTIFY.md).
//
// Rendering. A word is rendered once into an A8 mask straight from the TTF glyphs (tiny_ttf),
// cached by font, size and text. Blur is two smaller copies of that mask (downsampled, box
// blurred) drawn scaled back up, cross-faded with the sharp one: a full-resolution blur of a
// 300 px word every frame would cost far more than the ~42 ms a full-screen frame already costs
// on the Tab5. A style turns (song, position) into a scene: a background and a list of items
// (masks with a position, scale, rotation, colour and opacity, or plain rectangles). Each tick
// compares the scene with the last one and invalidates only items that changed.
#include "lyrics.h"
#include "big.h"
#include "cjk.h"
#include "src/core/lv_obj_event_private.h"   // lv_cover_check_info_t (cover_cb)
#include <ArduinoJson.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <list>
#include <memory>
#include <new>
#include <cstdlib>

#ifdef HOST_BUILD
#include <chrono>
static uint32_t us_now() {
    return (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
#else
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
static uint32_t us_now() { return (uint32_t)esp_timer_get_time(); }
#endif

extern "C" {
#define FONT(n) extern const unsigned char font_##n[]; extern const size_t font_##n##_size;
FONT(ly_figtree_800) FONT(ly_anton_400) FONT(ly_archivoblack_400) FONT(ly_fredoka_600) FONT(ly_marker_400)
#undef FONT
}

namespace ui {

// ---------------------------------------------------------------- song
bool parse_lyr(const char *json, size_t n, Song &out) {
    JsonDocument doc;
    if (deserializeJson(doc, json, n)) return false;
    Song s;
    s.id = doc["id"] | "";
    s.state = doc["state"] | "none";
    s.word_sync = doc["words"] | false;
    s.dur = out.dur;
    for (JsonObjectConst l : doc["lines"].as<JsonArrayConst>()) {
        LyLine line;
        line.ms = l["ms"] | 0;
        line.end = l["end"] | 0;
        line.text = l["text"] | "";
        JsonArrayConst w = l["w"];
        size_t i = 0, k = 0;
        const std::string &t = line.text;
        while (i < t.size()) {
            while (i < t.size() && t[i] == ' ') i++;
            size_t j = i;
            while (j < t.size() && t[j] != ' ') j++;
            if (j > i) {
                LyWord word;
                word.text = t.substr(i, j - i);
                word.ms = k < w.size() ? (int32_t)(w[k] | 0) : 0;
                line.words.push_back(word);
                k++;
            }
            i = j;
        }
        // Times missing or short: spread the words over the line.
        if (w.size() != line.words.size()) {
            int32_t span = std::max<int32_t>(300, (line.end > line.ms ? line.end : line.ms + 2000) - line.ms);
            for (size_t q = 0; q < line.words.size(); q++) line.words[q].ms = line.ms + (int32_t)(span * q / std::max<size_t>(1, line.words.size()));
        }
        if (line.end <= line.ms) line.end = line.ms + 3000;
        s.lines.push_back(std::move(line));
    }
    std::stable_sort(s.lines.begin(), s.lines.end(), [](const LyLine &a, const LyLine &b) { return a.ms < b.ms; });
    out = std::move(s);
    return true;
}

const char *ly_style_name(LyStyle s) {
    switch (s) {
    case LyStyle::Classic: return "Classic";
    case LyStyle::Bloom: return "Bloom";
    case LyStyle::Paper: return "Paper";
    case LyStyle::Brutal: return "Brutal";
    case LyStyle::Soft: return "Soft";
    case LyStyle::Marker: return "Marker";
    case LyStyle::Mix: return "Mix";
    }
    return "?";
}

static uint32_t fnv(const char *s, size_t n, uint32_t h = 2166136261u) {
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}
LyStyle ly_style_for(const std::string &id) { return (LyStyle)(fnv(id.data(), id.size()) % LY_STYLES); }

// ---------------------------------------------------------------- colour
namespace {
struct Hsv { float h, s, v; };
Hsv to_hsv(lv_color_t c) {
    float r = c.red / 255.f, g = c.green / 255.f, b = c.blue / 255.f;
    float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn, h = 0;
    if (d > 1e-5f) {
        if (mx == r) h = fmodf((g - b) / d + 6, 6);
        else if (mx == g) h = (b - r) / d + 2;
        else h = (r - g) / d + 4;
        h *= 60;
    }
    return {h, mx > 0 ? d / mx : 0, mx};
}
lv_color_t hsv(float h, float s, float v) {
    h = fmodf(h + 360, 360);
    s = std::clamp(s, 0.f, 1.f), v = std::clamp(v, 0.f, 1.f);
    float c = v * s, x = c * (1 - fabsf(fmodf(h / 60, 2) - 1)), m = v - c, r = 0, g = 0, b = 0;
    if (h < 60) r = c, g = x; else if (h < 120) r = x, g = c; else if (h < 180) g = c, b = x;
    else if (h < 240) g = x, b = c; else if (h < 300) r = x, b = c; else r = c, b = x;
    return lv_color_make((uint8_t)lroundf((r + m) * 255), (uint8_t)lroundf((g + m) * 255), (uint8_t)lroundf((b + m) * 255));
}
lv_color_t mix(lv_color_t a, lv_color_t b, float t) { return lv_color_mix(a, b, (uint8_t)std::clamp(t * 255.f, 0.f, 255.f)); }  // t=1: a
}  // namespace

lv_color_t ly_cover_colour(const uint16_t *px, int w, int h) {
    float weight[12] = {}, rs[12] = {}, gs[12] = {}, bs[12] = {}, total = 0, grey = 0;
    int step = std::max(1, std::min(w, h) / 48);
    for (int y = 0; y < h; y += step)
        for (int x = 0; x < w; x += step) {
            uint16_t p = px[y * w + x];
            lv_color_t c = lv_color_make(((p >> 11) & 31) << 3, ((p >> 5) & 63) << 2, (p & 31) << 3);
            Hsv v = to_hsv(c);
            float wgt = v.s * v.s * std::min(1.f, v.v * 1.6f) * (v.v > 0.12f);
            int b = (int)(v.h / 30) % 12;
            weight[b] += wgt, rs[b] += c.red * wgt, gs[b] += c.green * wgt, bs[b] += c.blue * wgt;
            total += wgt, grey += 1;
        }
    int best = (int)(std::max_element(weight, weight + 12) - weight);
    if (weight[best] < grey * 0.02f) return lv_color_hex(0x535353);
    float k = 1 / weight[best];
    return lv_color_make((uint8_t)(rs[best] * k), (uint8_t)(gs[best] * k), (uint8_t)(bs[best] * k));
}

// ---------------------------------------------------------------- masks
namespace {

enum Face : uint8_t { FIG, ANTON, ARCHIVO, FREDOKA, MARKER };

// The mask cache's storage, all of it in PSRAM. The firmware puts every allocation under 256 bytes
// in internal RAM (heap_caps_malloc_extmem_enable), and a cache of hundreds of masks, each with a
// few small row tables and a map node, ran it dry: Wi-Fi and the flush's DMA need it.
template <class T> struct PsAlloc {
    using value_type = T;
    PsAlloc() = default;
    template <class U> PsAlloc(const PsAlloc<U> &) {}
    T *allocate(size_t n) {
#ifdef HOST_BUILD
        void *p = malloc(n * sizeof(T));
#else
        void *p = big_malloc(n * sizeof(T));   // the region the cache shares with the swipe snapshots (big.h)
        if (!p) p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
        if (!p) throw std::bad_alloc();
        return (T *)p;
    }
    void deallocate(T *p, size_t) { if (!big_free(p)) free(p); }
    template <class U> bool operator==(const PsAlloc<U> &) const { return true; }
    template <class U> bool operator!=(const PsAlloc<U> &) const { return false; }
};
using Bytes = std::vector<uint8_t, PsAlloc<uint8_t>>;
using Rows = std::vector<uint16_t, PsAlloc<uint16_t>>;

struct Img {
    Bytes a;
    lv_image_dsc_t dsc{};
    int w = 0, h = 0;
    // Ink per row, [x0, x1) (x0 == x1: none), and the ink's box: the blitter skips the rest, and an
    // item's dirty area is its ink, not its padded image.
    Rows x0, x1;
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool inked() const { return bx1 > bx0 && by1 > by0; }
    void extents() {
        x0.assign(h, 0), x1.assign(h, 0);
        bx0 = w, by0 = h, bx1 = 0, by1 = 0;
        if (a.size() < (size_t)w * h) { bx0 = by0 = 0; return; }
        for (int y = 0; y < h; y++) {
            const uint8_t *r = &a[(size_t)y * w];
            int l = 0, rr = w;
            while (l < w && !r[l]) l++;
            if (l == w) continue;
            while (rr > l && !r[rr - 1]) rr--;
            x0[y] = (uint16_t)l, x1[y] = (uint16_t)rr;
            bx0 = std::min(bx0, l), bx1 = std::max(bx1, rr), by0 = std::min(by0, y), by1 = y + 1;
        }
        if (bx1 <= bx0) bx0 = by0 = bx1 = by1 = 0;
    }
    void wrap() {
        extents();
        dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        dsc.header.cf = LV_COLOR_FORMAT_A8;
        dsc.header.w = (uint32_t)w;
        dsc.header.h = (uint32_t)h;
        dsc.header.stride = (uint32_t)w;
        dsc.data = a.data();
        dsc.data_size = (uint32_t)a.size();
    }
};

struct Mask {
    Img img;
    int pad = 0, base = 0, adv = 0, px = 0;   // pen starts at x = pad, baseline at y = base
    int ink_top = 0, ink_bot = 0;             // rows the glyphs' boxes cover, top inclusive, bottom exclusive
    // Blurred copies: 1/div the size with `bpad` blank pixels round them, drawn scaled up by div.
    Img blur[2]; int div[2] = {0, 0}, bpad[2] = {0, 0};
    Img outline; int opad = 0;                // the word grown by opad, same origin minus opad
    // Baked turns: a copy of one of the images above turned by rot (tenths of a degree) about its
    // centre, drawn as a plain copy instead of a turned one every frame (rotated()).
    struct Rot { const Img *src; int rot; Img out; uint32_t used; };   // used: the tick it was last asked for
    std::list<Rot, PsAlloc<Rot>> rots;
    uint32_t used = 0;
    bool failed = false;                      // no memory for it: drawn as nothing, made again later
    // A word's mask can be made again where it is (layouts point at it): what it was made from.
    bool is_text = false; Face face = FIG; std::string text; uint32_t retry_at = 0;
    size_t bytes() const {
        size_t b = img.a.size() + blur[0].a.size() + blur[1].a.size() + outline.a.size() + sizeof(Mask);
        b += (img.x0.size() + blur[0].x0.size() + blur[1].x0.size() + outline.x0.size()) * 4;
        for (auto &r : rots) b += r.out.a.size() + r.out.x0.size() * 4 + sizeof(r);
        return b;
    }
};

uint32_t g_frame = 1;
std::map<std::string, std::unique_ptr<Mask>, std::less<std::string>, PsAlloc<std::pair<const std::string, std::unique_ptr<Mask>>>> g_masks;
const size_t MAX_MASKS = 320;   // and never more than this many: their names and Mask objects aside, each costs a little internal RAM
size_t g_mask_bytes = 0;
// On the Tab5 the cache lives in the region it shares with the swipe snapshots (big.h; they are
// dropped while the lyrics are open, ui_drop_shots) and may fill it. Without the region: running
// PSRAM dry stalls LVGL, so the cache may grow while 2.5 MB stays free, up to 9 MB, never below 1 MB.
size_t mask_budget() {
#ifdef HOST_BUILD
    static const size_t b = getenv("LY_BUDGET_KB") ? (size_t)atol(getenv("LY_BUDGET_KB")) << 10 : 64u << 20;   // tests: the Tab5's squeeze
    return b;
#else
    if (big_active()) return big_capacity() - (3u << 19);   // the region (big.h): 1.5 MB kept for row tables and blur scratch
    const long free_now = (long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const long b = (long)g_mask_bytes + free_now - (5l << 19);
    return (size_t)std::clamp(b, 1l << 20, 9l << 20);
#endif
}
uint32_t g_made = 0, g_make_us = 0, g_baked = 0;
// Made ahead: the next line's layout is built while this one plays, at most one new mask a tick and
// none in a tick that made anything else. Past that, text_mask throws NotYet; the layout is built
// again next tick, one more of its words made (see ahead()).
struct NotYet {};
bool g_ahead = false;
struct Ahead { Ahead() { g_ahead = true; } ~Ahead() { g_ahead = false; } };
bool g_force_full = false;   // debug (ly_force_full)
uint32_t g_fail_tick = 0, g_tot_fail_draw = 0, g_tot_fail_make = 0;   // words drawn as nothing for want of memory
uint64_t g_tot_tick = 0, g_tot_draw = 0, g_tot_make = 0, g_tot_bg = 0, g_tot_plain = 0, g_tot_tf = 0, g_tot_build = 0;   // running totals (ly_totals)

const lv_font_t *face_font(Face f, int px) {
    struct Entry { lv_font_t *font, *cjk; uint32_t used; };   // cjk: its Korean and Japanese (cjk.h)
    static std::map<uint32_t, Entry> fonts;
    uint32_t key = (uint32_t)f << 16 | (uint32_t)px;
    auto it = fonts.find(key);
    if (it != fonts.end()) { it->second.used = g_frame; return it->second.font; }
    if (fonts.size() >= 12) {   // drop the least recently used size (Mix sets a line in five faces)
        auto old = std::min_element(fonts.begin(), fonts.end(), [](auto &a, auto &b) { return a.second.used < b.second.used; });
        lv_tiny_ttf_destroy(old->second.font);
        lv_tiny_ttf_destroy(old->second.cjk);
        fonts.erase(old);
    }
    const unsigned char *d = nullptr; size_t n = 0;
    switch (f) {
    case FIG: d = font_ly_figtree_800, n = font_ly_figtree_800_size; break;
    case ANTON: d = font_ly_anton_400, n = font_ly_anton_400_size; break;
    case ARCHIVO: d = font_ly_archivoblack_400, n = font_ly_archivoblack_400_size; break;
    case FREDOKA: d = font_ly_fredoka_600, n = font_ly_fredoka_600_size; break;
    case MARKER: d = font_ly_marker_400, n = font_ly_marker_400_size; break;
    }
    lv_font_t *font = lv_tiny_ttf_create_data_ex(d, n, px, LV_FONT_KERNING_NORMAL, 1);   // each glyph is drawn once, into a word mask
    lv_font_t *cjk = cjk_font_create(px, 1);
    font->fallback = cjk;
    fonts[key] = {font, cjk, g_frame};
    return font;
}

uint32_t utf8_next(const std::string &s, size_t &i) {
    uint8_t c = (uint8_t)s[i++];
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    uint32_t cp = c & (0x3F >> extra);
    while (extra-- && i < s.size()) cp = cp << 6 | ((uint8_t)s[i++] & 0x3F);
    return cp;
}

// Advance width of `s` at `px`, without rasterising.
int text_width(Face f, int px, const std::string &s) {
    const lv_font_t *font = face_font(f, px);
    int w = 0;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = utf8_next(s, i);
        size_t j = i;
        uint32_t next = j < s.size() ? utf8_next(s, j) : 0;
        lv_font_glyph_dsc_t g{};
        if (lv_font_get_glyph_dsc(font, &g, cp, next)) w += g.adv_w;
    }
    return w;
}

void box_blur(Bytes &a, int w, int h, int r) {
    if (r <= 0) return;
    std::vector<uint8_t> tmp(std::max(w, h));
    const int n = 2 * r + 1;
    for (int y = 0; y < h; y++) {   // rows
        uint8_t *row = &a[y * w];
        int sum = 0;
        for (int x = -r; x <= r; x++) sum += row[std::clamp(x, 0, w - 1)];
        for (int x = 0; x < w; x++) {
            tmp[x] = (uint8_t)(sum / n);
            sum += row[std::min(x + r + 1, w - 1)] - row[std::max(x - r, 0)];
        }
        memcpy(row, tmp.data(), w);
    }
    for (int x = 0; x < w; x++) {   // columns
        int sum = 0;
        for (int y = -r; y <= r; y++) sum += a[std::clamp(y, 0, h - 1) * w + x];
        for (int y = 0; y < h; y++) {
            tmp[y] = (uint8_t)(sum / n);
            sum += a[std::min(y + r + 1, h - 1) * w + x] - a[std::max(y - r, 0) * w + x];
        }
        for (int y = 0; y < h; y++) a[y * w + x] = tmp[y];
    }
}

// Room for an allocation of `bytes` in PSRAM: drops the least recently used masks this frame does
// not use until a block that big is free. The Tab5 has ~5 MB left, in pieces; a failed allocation
// throws, and an uncaught bad_alloc reboots it. On the host there is always room.
bool make_room(size_t bytes) {
#ifdef HOST_BUILD
    // LY_CAP_KB: tests can run out of room like the Tab5 (the cache may not pass the cap).
    static const size_t cap = getenv("LY_CAP_KB") ? (size_t)atol(getenv("LY_CAP_KB")) << 10 : 0;
    while (cap && g_mask_bytes + bytes > cap) {
        auto old = g_masks.end();
        for (auto it = g_masks.begin(); it != g_masks.end(); ++it)
            if (it->second->used < g_frame && (old == g_masks.end() || it->second->used < old->second->used)) old = it;
        if (old == g_masks.end()) return false;
        g_mask_bytes -= old->second->bytes();
        g_masks.erase(old);
    }
    return true;
#else
    if (big_active()) {   // the cache lives in the region (big.h)
        const size_t want = bytes + (64u << 10);
        while (big_largest() < want) {
            auto old = g_masks.end();
            for (auto it = g_masks.begin(); it != g_masks.end(); ++it)
                if (it->second->used < g_frame && (old == g_masks.end() || it->second->used < old->second->used)) old = it;
            if (old == g_masks.end()) break;
            g_mask_bytes -= old->second->bytes();
            g_masks.erase(old);
        }
        if (big_largest() >= want) return true;
        // Still taken (the snapshots, in the moment the lyrics open): the general heap, as before.
    }
    const size_t need = bytes + (384u << 10);   // and some left for LVGL and the link
    while (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < need) {
        auto old = g_masks.end();
        for (auto it = g_masks.begin(); it != g_masks.end(); ++it)
            if (it->second->used < g_frame && (old == g_masks.end() || it->second->used < old->second->used)) old = it;
        if (old == g_masks.end()) return false;
        g_mask_bytes -= old->second->bytes();
        g_masks.erase(old);
    }
    return true;
#endif
}

void make_blur(Mask &m, int level) {
    Img &b = m.blur[level];
    if (!b.a.empty() || m.failed) return;
    uint32_t t0 = us_now();
    const int div = std::max(2, m.px / (level == 0 ? 40 : 16));
    const int r = level == 0 ? 2 : 3, pad = r * 3 + 2;
    b.w = (m.img.w + div - 1) / div + 2 * pad;
    b.h = (m.img.h + div - 1) / div + 2 * pad;
    if (!make_room((size_t)b.w * b.h * 5)) return;   // the copy and its int sums
    try {
        b.a.assign((size_t)b.w * b.h, 0);
        // Box-average div x div blocks (sums in ints, then scaled).
        std::vector<uint32_t> sum((size_t)b.w * b.h, 0);
        for (int y = 0; y < m.img.h; y++) {
            const uint8_t *row = &m.img.a[y * m.img.w];
            uint32_t *dst = &sum[(size_t)(y / div + pad) * b.w + pad];
            for (int x = 0; x < m.img.w; x++) dst[x / div] += row[x];
        }
        const uint32_t area = (uint32_t)(div * div);
        for (size_t i = 0; i < sum.size(); i++) b.a[i] = (uint8_t)std::min<uint32_t>(255, sum[i] / area);
        for (int pass = 0; pass < 3; pass++) box_blur(b.a, b.w, b.h, r);
        // The box blur's long faint fringe (1-2 % alpha, below an RGB565 step) is cleared: the ink
        // box, which is what gets drawn and redrawn, shrinks to the glow that shows (a 260 px word's
        // heavy blur covered ~640k pixels, most of them this fringe).
        for (auto &v : b.a) if (v < 6) v = 0;
    } catch (const std::bad_alloc &) { b.a = {}; return; }   // drawn sharp this time
    b.wrap();
    m.div[level] = div;
    m.bpad[level] = pad;
    g_mask_bytes += b.a.size() + b.x0.size() * 4;
    g_made++;
    g_make_us += us_now() - t0, g_tot_make += us_now() - t0;
}

// The word grown by about px/20 with a soft round edge: blurred, then thresholded up.
void make_outline(Mask &m) {
    if (!m.outline.a.empty() || m.failed) return;
    const uint32_t t0 = us_now();
    Img &o = m.outline;
    const int r = std::max(3, m.px / 22);
    o.w = m.img.w + 2 * r, o.h = m.img.h + 2 * r;
    if (!make_room((size_t)o.w * o.h)) return;
    try {
        o.a.assign((size_t)o.w * o.h, 0);
        for (int y = 0; y < m.img.h; y++) memcpy(&o.a[(size_t)(y + r) * o.w + r], &m.img.a[(size_t)y * m.img.w], m.img.w);
        box_blur(o.a, o.w, o.h, (r + 1) / 2);
        box_blur(o.a, o.w, o.h, (r + 1) / 2);
    } catch (const std::bad_alloc &) { o.a = {}; return; }
    for (auto &v : o.a) v = (uint8_t)std::clamp((v - 10) * 6, 0, 255);
    o.wrap();
    m.opad = r;
    g_mask_bytes += o.a.size() + o.x0.size() * 4;
    g_made++;
    g_make_us += us_now() - t0, g_tot_make += us_now() - t0;
}

void evict() {
    const size_t budget = mask_budget();
    while (g_mask_bytes > budget || g_masks.size() > MAX_MASKS) {
        auto old = g_masks.end();
        for (auto it = g_masks.begin(); it != g_masks.end(); ++it)
            if (it->second->used + 1 < g_frame && (old == g_masks.end() || it->second->used < old->second->used)) old = it;
        if (old == g_masks.end()) return;
        g_mask_bytes -= old->second->bytes();
        g_masks.erase(old);
    }
}

Mask *text_mask(Face f, int px, const std::string &s) {
    static std::string key;   // reused: a lookup allocates nothing
    key.clear();
    key += (char)('A' + f);
    char num[12];
    key.append(num, (size_t)snprintf(num, sizeof num, "%d", px));
    key += '|';
    key += s;
    // A mask's address never changes while it is cached (layouts and items point at it): one that
    // failed is made again in place.
    auto it = g_masks.find(key);
    if (it != g_masks.end()) {
        it->second->used = g_frame;
        if (!it->second->failed) return it->second.get();
        if (g_ahead && g_made) throw NotYet{};
        g_mask_bytes -= it->second->bytes();
    } else {
        if (g_ahead && g_made) throw NotYet{};
        it = g_masks.emplace(key, std::make_unique<Mask>()).first;
    }
    Mask *m = it->second.get();
    const uint32_t retry_at = m->retry_at;
    *m = Mask();
    m->used = g_frame;   // make_room must not drop it
    m->is_text = true, m->face = f, m->text = s, m->retry_at = retry_at;
    uint32_t t0 = us_now();
    const lv_font_t *font = face_font(f, px);
    m->px = px;
    m->pad = px / 6 + 2;
    const int lh = font->line_height;
    m->base = m->pad + lh - font->base_line;
    struct G { uint32_t cp, next; int x; };
    std::vector<G> gs;
    int pen = 0;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = utf8_next(s, i);
        size_t j = i;
        uint32_t next = j < s.size() ? utf8_next(s, j) : 0;
        lv_font_glyph_dsc_t g{};
        if (!lv_font_get_glyph_dsc(font, &g, cp, next)) continue;
        if (g.box_w && g.box_h) {
            const int gy = m->base - g.box_h - g.ofs_y;
            if (m->ink_bot <= m->ink_top) m->ink_top = gy, m->ink_bot = gy + g.box_h;
            else m->ink_top = std::min(m->ink_top, gy), m->ink_bot = std::max(m->ink_bot, gy + (int)g.box_h);
        }
        gs.push_back({cp, next, pen});
        pen += g.adv_w;
    }
    m->adv = pen;
    Img &im = m->img;
    im.w = pen + 2 * m->pad;
    im.h = lh + 2 * m->pad;
    // Only the rows the glyphs cover (and a clear row either side, for the filtering) are kept: a
    // line's height is mostly empty (an uppercase word at 400 px is ~60% air). Every placement
    // goes through base, which moves with the crop.
    if (m->ink_bot > m->ink_top) {
        const int top = std::max(0, m->ink_top - 2), bot = std::min(im.h, m->ink_bot + 2);
        im.h = bot - top;
        m->base -= top, m->ink_top -= top, m->ink_bot -= top;
    }
    // The mask, and a glyph bitmap from tiny_ttf (LVGL's heap: a failure there is an LVGL assert).
    m->failed = !make_room((size_t)im.w * im.h + (size_t)lh * lh);
    if (!m->failed) try { im.a.assign((size_t)im.w * im.h, 0); } catch (const std::bad_alloc &) { m->failed = true; }
    if (m->failed) {
        im.a = {};
        m->used = g_frame;
        g_mask_bytes += m->bytes();
        g_tot_fail_make++;
        return m;
    }
    for (const G &q : gs) {
        lv_font_glyph_dsc_t g{};
        if (!lv_font_get_glyph_dsc(font, &g, q.cp, q.next) || !g.box_w || !g.box_h) continue;
        const lv_draw_buf_t *buf = (const lv_draw_buf_t *)lv_font_get_glyph_bitmap(&g, nullptr);
        if (buf && g.format == LV_FONT_GLYPH_FORMAT_A8) {
            const int gx = m->pad + q.x + g.ofs_x, gy = m->base - g.box_h - g.ofs_y;
            const uint32_t stride = buf->header.stride ? buf->header.stride : g.box_w;
            for (int y = 0; y < g.box_h; y++) {
                int dy = gy + y;
                if (dy < 0 || dy >= im.h) continue;
                const uint8_t *src = buf->data + (size_t)y * stride;
                uint8_t *dst = &im.a[(size_t)dy * im.w];
                for (int x = 0; x < g.box_w; x++) {
                    int dx = gx + x;
                    if (dx >= 0 && dx < im.w && src[x] > dst[dx]) dst[dx] = src[x];
                }
            }
        }
        lv_font_glyph_release_draw_data(&g);
    }
    im.wrap();
    m->used = g_frame;
    g_mask_bytes += m->bytes();
    g_made++;
    g_make_us += us_now() - t0, g_tot_make += us_now() - t0;
#ifdef HOST_BUILD
    if (getenv("LY_MAKELOG")) fprintf(stderr, "make text %s %ux%u %u us\n", key.c_str(), im.w, im.h, us_now() - t0);
#endif
    return m;
}

// ---------------------------------------------------------------- procedural shapes
enum Shape { SPLAT, BURST, DOTS, RING, CLOVER, SWASH, DISC, GRAIN, SHAPES };

float hash01(uint32_t a, uint32_t b = 0) {
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return (h & 0xFFFFFF) / 16777216.f;
}
inline uint8_t cov(float d) { return (uint8_t)(std::clamp(d + 0.5f, 0.f, 1.f) * 255); }   // d: distance inside the edge, px

// atan2 to ~0.005 rad: plenty for a wobble, and several times cheaper than atan2f on the P4.
inline float fast_atan2(float y, float x) {
    const float ax = fabsf(x), ay = fabsf(y);
    const float a = std::min(ax, ay) / (std::max(ax, ay) + 1e-9f), q = a * a;
    float r = ((-0.0464964749f * q + 0.15931422f) * q - 0.327622764f) * q * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0) r = 3.14159274f - r;
    return y < 0 ? -r : r;
}

// A radius (or wobble) round the circle, tabulated: per pixel, one lookup instead of three sines.
struct Polar {
    static constexpr int N = 1024;
    float v[N + 1];
    template <class F> explicit Polar(F f) {
        for (int i = 0; i <= N; i++) v[i] = f(-3.14159265f + 6.2831853f * i / N);
    }
    float operator()(float th) const {
        float u = (th + 3.14159265f) * (N / 6.2831853f);
        int i = std::clamp((int)u, 0, N - 1);
        float f = u - i;
        return v[i] + (v[i + 1] - v[i]) * f;
    }
};

// Shapes are made at the size and angle they are drawn, so drawing them is a plain copy (LVGL's
// scaled and rotated images cost ~0.3 us a pixel on the Tab5). scale: 1 = the design size; rot:
// degrees (the splat only). They share the words' cache and budget, except the grain tile.
Mask *shape_mask(Shape s, int variant, float scale = 1, float rot = 0, bool make = true) {
    variant &= 3;
    scale = std::clamp(roundf(scale * 20) / 20, 0.2f, 1.5f);   // steps of 0.05
    const int rq = ((int)lroundf(rot / 15) % 24 + 24) % 24;      // steps of 15 degrees
    static std::unique_ptr<Mask> grain;
    if (s == GRAIN && grain && !grain->failed) return grain.get();
    char kb[40];
    snprintf(kb, sizeof kb, "#%d:%d:%d:%d", (int)s, variant, (int)lroundf(scale * 20), rq);
    const std::string key = kb;
    Mask *m = nullptr;
    if (s == GRAIN) grain = std::make_unique<Mask>(), m = grain.get();
    else {
        auto it = g_masks.find(key);
        if (it != g_masks.end()) {
            it->second->used = g_frame;
            if (!it->second->failed) return it->second.get();
            if (!make) return nullptr;
            g_mask_bytes -= it->second->bytes();
        } else if (!make) return nullptr;
        else it = g_masks.emplace(key, std::make_unique<Mask>()).first;
        m = it->second.get();
        *m = Mask();
        m->used = g_frame;
    }
    uint32_t t0 = us_now();
    Img &im = m->img;
    const uint32_t seed = (uint32_t)s * 977 + (uint32_t)variant * 131 + 7;
    auto R = [&](int k) { return hash01(seed, (uint32_t)k); };
    int bw = 0, bh = 0;   // the design size
    switch (s) {
    case SPLAT: bw = bh = 640; break;
    case BURST: bw = 1160, bh = 660; break;
    case DOTS: case CLOVER: bw = 1280, bh = 720; scale = 1; break;
    case RING: bw = 1240, bh = 700; break;
    case SWASH: bw = 900, bh = 120; break;
    case DISC: bw = bh = 520; break;
    case GRAIN: bw = bh = 128; scale = 1; break;   // 32 KB as an RGB565 tile: fits internal RAM
    default: break;
    }
    // A big shape is worked out at half size and scaled up once (its edges are soft anyway): the
    // per-pixel maths over a whole screen cost a card change 100-250 ms.
    const int fw = std::max(1, (int)lroundf(bw * scale)), fh = std::max(1, (int)lroundf(bh * scale));   // the mask's size
    const bool half = s != GRAIN && s != SWASH && (long)fw * fh > 120000;
    const float sc = half ? scale / 2 : scale, inv = 1 / sc;
    im.w = half ? (fw + 1) / 2 : fw, im.h = half ? (fh + 1) / 2 : fh;
    m->px = 200;
    m->adv = fw;
    m->base = fh / 2;
    m->failed = !make_room((size_t)im.w * im.h * (s == GRAIN ? 3 : 1) + (half ? (size_t)fw * fh : 0));
    if (!m->failed) try { im.a.assign((size_t)im.w * im.h, 0); } catch (const std::bad_alloc &) { m->failed = true; }
    if (m->failed) {
        im.a = {};
        if (s != GRAIN) g_mask_bytes += m->bytes();
        return m;
    }
    // Pixel (x, y) at design coordinates (X, Y) round the centre; distances back to pixels for the edge.
    const float cx = bw / 2.f, cy = bh / 2.f;
    auto X = [&](int x) { return (x + 0.5f) * inv - cx; };
    auto Y = [&](int y) { return (y + 0.5f) * inv - cy; };
    auto put = [&](int x, int y, uint8_t v) { uint8_t &d = im.a[(size_t)y * im.w + x]; if (v > d) d = v; };
    auto edge = [&](float d) { return cov(d * sc); };   // d: design px inside the edge
    // The pixel columns whose centres fall in design x [u0, u1] (round the centre), a column of margin
    // either side: a row's work is then its band of ink, not the whole width.
    auto cols = [&](float u0, float u1, int &xa, int &xb) {
        xa = std::max(0, (int)floorf((u0 + cx) * sc - 0.5f) - 1), xb = std::min(im.w, (int)ceilf((u1 + cx) * sc - 0.5f) + 2);
    };
    auto disc = [&](float x0, float y0, float r, float wob, float ph) {   // design coordinates from the top left
        const int ya = std::max(0, (int)((y0 - r * 1.3f) * sc)), yb = std::min(im.h, (int)((y0 + r * 1.3f) * sc) + 1);
        const int xa = std::max(0, (int)((x0 - r * 1.3f) * sc)), xb = std::min(im.w, (int)((x0 + r * 1.3f) * sc) + 1);
        for (int y = ya; y < yb; y++)
            for (int x = xa; x < xb; x++) {
                float dx = (x + 0.5f) * inv - x0, dy = (y + 0.5f) * inv - y0, th = fast_atan2(dy, dx);
                float rr = r * (1 + wob * sinf(3 * th + ph) + wob * 0.6f * sinf(5 * th + ph * 1.7f));
                put(x, y, edge(rr - sqrtf(dx * dx + dy * dy)));
            }
    };
    switch (s) {
    case SPLAT: {   // a wobbly ink blob with droplets round it, turned by rot
        const float a = R(1) * 6.28f, b = R(2) * 6.28f, c = R(3) * 6.28f, turn = rq * 15 * 3.14159265f / 180;
        Polar r([&](float th) { th -= turn; return 215 * (1 + 0.16f * sinf(3 * th + a) + 0.09f * sinf(5 * th + b) + 0.05f * sinf(11 * th + c)); });
        const float lo = 215 * 0.69f - 2, hi = 215 * 1.31f + 2;
        for (int y = 0; y < im.h; y++) {
            const float dy = Y(y);
            if (fabsf(dy) > hi) continue;
            int xa, xb;
            const float ro = sqrtf(hi * hi - dy * dy);
            cols(-ro, ro, xa, xb);
            for (int x = xa; x < xb; x++) {
                float dx = X(x), rho = sqrtf(dx * dx + dy * dy);
                if (rho > hi) continue;
                put(x, y, rho < lo ? 255 : edge(r(fast_atan2(dy, dx)) - rho));
            }
        }
        for (int k = 0; k < 7; k++) {
            float th = R(10 + k) * 6.28f + turn, d = 250 + R(20 + k) * 50, rr = 9 + R(30 + k) * 18;
            disc(cx + cosf(th) * d, cy + sinf(th) * d, rr, 0.1f, th);
        }
        break;
    }
    case BURST: {   // a spiky outlined starburst, wider than tall
        const float ph = R(1);
        Polar r([&](float th) {
            float saw = fmodf(th / 6.2832f * 13 + ph + 10, 1.f), tri = 1 - 4 * fabsf(saw - 0.5f);   // tri: -1..1
            return 470 * (1 + 0.13f * tri + 0.03f * sinf(th * 3 + ph * 6));
        });
        const float band = 470 * 0.16f + 24, ro = 470 + band, ri = 470 - band;
        for (int y = 0; y < im.h; y++) {
            const float v = Y(y) * 1.75f;
            if (fabsf(v) > ro) continue;
            const float uo = sqrtf(ro * ro - v * v), ui = fabsf(v) < ri ? sqrtf(ri * ri - v * v) : 0;
            for (int side = 0; side < 2; side++) {   // the band either side of the hollow middle
                int xa, xb;
                if (side == 0) cols(-uo, -ui, xa, xb);
                else cols(ui, uo, xa, xb);
                for (int x = xa; x < xb; x++) {
                    float u = X(x), rho = sqrtf(u * u + v * v);
                    if (fabsf(rho - 470) > band) continue;
                    put(x, y, edge(22 - fabsf(rho - r(fast_atan2(v, u)))));
                }
            }
        }
        break;
    }
    case DOTS:
        for (int k = 0; k < 30; k++) {
            float x = R(k) * bw, y = R(100 + k) * bh;
            if (fabsf(x - cx) < 380 && fabsf(y - cy) < 120) y = y < cy ? y - 160 : y + 160;
            disc(x, y, 12 + R(200 + k) * 16, 0.12f, R(300 + k) * 6);
        }
        break;
    case RING: {    // a hand-drawn rounded-rectangle loop
        const float a = 540, b = 270, ph = R(1) * 6.28f;
        Polar wob([&](float th) { return 1 + 0.035f * sinf(4 * th + ph) + 0.02f * sinf(9 * th + ph * 2); });
        const float o4 = powf(1.17f, 4), i4 = powf(0.83f, 4);
        for (int y = 0; y < im.h; y++) {
            const float v = Y(y) / b, v4 = v * v * v * v;
            if (v4 > o4) continue;
            const float uo = sqrtf(sqrtf(o4 - v4)) * a, ui = v4 < i4 ? sqrtf(sqrtf(i4 - v4)) * a : 0;
            for (int side = 0; side < 2; side++) {   // the loop's two sides in this row
                int xa, xb;
                if (side == 0) cols(-uo, -ui, xa, xb);
                else cols(ui, uo, xa, xb);
                for (int x = xa; x < xb; x++) {
                    float u = X(x) / a, u2 = u * u, v2 = v * v;
                    float S0 = sqrtf(sqrtf(u2 * u2 + v2 * v2));
                    if (fabsf(S0 - 1) > 0.17f) continue;
                    put(x, y, edge(26 - fabsf((S0 / wob(fast_atan2(v, u)) - 1) * b)));
                }
            }
        }
        break;
    }
    case CLOVER:
        for (int k = 0; k < 6; k++) {
            float x = 90 + R(k) * (bw - 180), y = 80 + R(50 + k) * (bh - 160), r = 40 + R(80 + k) * 30, th = R(90 + k) * 6.28f;
            if (fabsf(x - cx) < 300 && fabsf(y - cy) < 110) y = y < cy ? y - 200 : y + 200;
            for (int l = 0; l < 4; l++) disc(x + cosf(th + l * 1.5708f) * r * 0.85f, y + sinf(th + l * 1.5708f) * r * 0.85f, r * 0.62f, 0.06f, l);
        }
        break;
    case SWASH: {   // a tapered brush stroke, left to right
        for (int x = 0; x < im.w; x++) {
            float f = (x + 0.5f) / im.w;
            float yc = 64 + 20 * sinf(3.1416f * f * 1.3f + 0.4f) - 22 * f;
            float th = 5 + 13 * sinf(3.1416f * std::min(1.f, f * 1.1f));
            for (int y = 0; y < im.h; y++) put(x, y, edge(th / 2 - fabsf((y + 0.5f) * inv - yc)));
        }
        break;
    }
    case DISC:
        for (int y = 0; y < im.h; y++)
            for (int x = 0; x < im.w; x++) {
                float dx = X(x), dy = Y(y), d = sqrtf(dx * dx + dy * dy);
                float t = std::clamp((250 - d) / 60.f, 0.f, 1.f);
                put(x, y, (uint8_t)(t * t * (3 - 2 * t) * 255));
            }
        break;
    case GRAIN: {   // print grain: speckles over a soft mottle (tiles seamlessly: hash only); room made above
        std::vector<uint8_t> raw((size_t)im.w * im.h), mott((size_t)im.w * im.h);
        for (int i = 0; i < im.w * im.h; i++) raw[i] = (uint8_t)(hash01(seed, i) * 255);
        for (int pass = 0; pass < 2; pass++) {   // box blur r=6, wrapping at the tile's edges
            for (int y = 0; y < im.h; y++)
                for (int x = 0; x < im.w; x++) {
                    int sum = 0;
                    for (int k = -6; k <= 6; k++) sum += raw[y * im.w + ((x + k) & (im.w - 1))];
                    mott[y * im.w + x] = (uint8_t)(sum / 13);
                }
            for (int y = 0; y < im.h; y++)
                for (int x = 0; x < im.w; x++) {
                    int sum = 0;
                    for (int k = -6; k <= 6; k++) sum += mott[((y + k) & (im.h - 1)) * im.w + x];
                    raw[y * im.w + x] = (uint8_t)(sum / 13);
                }
        }
        mott = raw;
        for (int y = 0; y < im.h; y++)
            for (int x = 0; x < im.w; x++) {
                float n = hash01(seed + 1, (uint32_t)(y * im.w + x));
                float sp = n > 0.93f ? (n - 0.93f) / 0.07f : 0;
                float mo = std::clamp((mott[y * im.w + x] - 118) * 9.f, 0.f, 255.f);
                im.a[(size_t)y * im.w + x] = (uint8_t)std::clamp(mo * 0.45f + sp * 255 * 0.8f + n * 40, 0.f, 255.f);
            }
        break;
    }
    default: break;
    }
    if (half) {   // bilinear up to the full size, over the rows that have ink, skipping clear 2x2s
        im.extents();
        Bytes out;
        try { out.assign((size_t)fw * fh, 0); } catch (const std::bad_alloc &) { im.a = {}; m->failed = true; g_mask_bytes += m->bytes(); return m; }
        const float kx = (float)im.w / fw, ky = (float)im.h / fh;
        Rows xi0((size_t)fw), xi1((size_t)fw), xw((size_t)fw);   // per output column: the two source columns, the right one's weight
        for (int x = 0; x < fw; x++) {
            const float sx = (x + 0.5f) * kx - 0.5f;
            const int x0 = std::clamp((int)floorf(sx), 0, im.w - 1);
            xi0[x] = (uint16_t)x0, xi1[x] = (uint16_t)std::min(im.w - 1, x0 + 1);
            xw[x] = (uint16_t)std::clamp((int)((sx - x0) * 256), 0, 256);
        }
        for (int y = 0; y < fh; y++) {
            const float sy = (y + 0.5f) * ky - 0.5f;
            const int y0 = std::clamp((int)floorf(sy), 0, im.h - 1), y1 = std::min(im.h - 1, y0 + 1);
            const uint32_t fv = (uint32_t)std::clamp((int)((sy - y0) * 256), 0, 256), gv = 256 - fv;
            const int l = std::min(im.x0[y0], im.x0[y1]), r = std::max(im.x1[y0], im.x1[y1]);
            if (r <= l) continue;
            const uint8_t *r0 = &im.a[(size_t)y0 * im.w], *r1 = &im.a[(size_t)y1 * im.w];
            uint8_t *o = &out[(size_t)y * fw];
            const int xa = std::max(0, (int)((l - 1) / kx)), xb = std::min(fw, (int)((r + 1) / kx) + 1);
            for (int x = xa; x < xb; x++) {
                const int x0 = xi0[x], x1 = xi1[x];
                const uint32_t a00 = r0[x0], a01 = r0[x1], a10 = r1[x0], a11 = r1[x1];
                if (!(a00 | a01 | a10 | a11)) continue;
                const uint32_t fu = xw[x], gu = 256 - fu;
                o[x] = (uint8_t)(((a00 * gu + a01 * fu) * gv + (a10 * gu + a11 * fu) * fv) >> 16);
            }
        }
        im.a.swap(out);
        im.w = fw, im.h = fh;
    }
    im.wrap();
    g_make_us += us_now() - t0, g_tot_make += us_now() - t0;
    g_made++;
    if (s != GRAIN) g_mask_bytes += m->bytes();
#ifdef HOST_BUILD
    if (getenv("LY_MAKELOG")) fprintf(stderr, "make shape %s %ux%u %u us\n", kb, im.w, im.h, us_now() - t0);
#endif
    return m;
}

// ---------------------------------------------------------------- scene
// src turned by rot (tenths of a degree) about its centre, made once and kept with the mask (its
// bytes count against the cache). Null while it is not made: at most one a tick, none on a tick
// that made masks, so a word drawn turned for its first frames turns into plain copies after.
const Mask::Rot *rotated(Mask &m, const Img &src, int rot) {
    for (auto &r : m.rots) if (r.src == &src && r.rot == rot) { r.used = g_frame; return &r; }
    if (g_made || g_baked || !src.inked()) return nullptr;
    const uint32_t t0 = us_now();
    // A word turned many ways (a tilt animating, or a word shared by lines that each turn it): keep
    // the few asked for last. Never one drawn this tick or the last: a word on screen and the same
    // word made ready for the next line would take turns pushing each other out, each baked again
    // every tick.
    if (m.rots.size() >= 4) {
        auto old = m.rots.end();
        for (auto it = m.rots.begin(); it != m.rots.end(); ++it)
            if (it->used + 1 < g_frame && (old == m.rots.end() || it->used < old->used)) old = it;
        if (old == m.rots.end()) return nullptr;   // all in use: drawn turned this time
        g_mask_bytes -= old->out.a.size() + old->out.x0.size() * 4 + sizeof(*old);
        m.rots.erase(old);
    }
    const float th = rot * 3.14159265f / 1800, cs = cosf(th), sn = sinf(th);
    const float cx = src.w / 2.f, cy = src.h / 2.f;
    float ex = 0, ey = 0;   // the turned ink box's half extents
    for (int k = 0; k < 4; k++) {
        const float u = (k & 1 ? src.bx1 : src.bx0) - cx, v = (k & 2 ? src.by1 : src.by0) - cy;
        ex = std::max(ex, fabsf(u * cs - v * sn)), ey = std::max(ey, fabsf(u * sn + v * cs));
    }
    Img out;
    out.w = 2 * (int)ceilf(ex) + 4, out.h = 2 * (int)ceilf(ey) + 4;
    const size_t bytes = (size_t)out.w * out.h;
    if (!make_room(bytes)) return nullptr;
    try { out.a.assign(bytes, 0); } catch (const std::bad_alloc &) { return nullptr; }
    const float ox = out.w / 2.f, oy = out.h / 2.f;
    const int32_t dudx = (int32_t)lroundf(cs * 65536), dvdx = (int32_t)lroundf(-sn * 65536);
    for (int Y = 0; Y < out.h; Y++) {
        const float dx = 0.5f - ox, dy = Y + 0.5f - oy;
        int32_t u = (int32_t)lroundf((cx + cs * dx + sn * dy - 0.5f) * 65536), v = (int32_t)lroundf((cy - sn * dx + cs * dy - 0.5f) * 65536);
        uint8_t *o = &out.a[(size_t)Y * out.w];
        for (int X = 0; X < out.w; X++, u += dudx, v += dvdx) {
            const int iu = u >> 16, iv = v >> 16;
            if (iu < -1 || iv < -1 || iu >= src.w || iv >= src.h) continue;
            auto at = [&](int xx, int yy) -> uint32_t { return xx < 0 || yy < 0 || xx >= src.w || yy >= src.h ? 0 : src.a[(size_t)yy * src.w + xx]; };
            const uint32_t fu = (uint32_t)(u >> 8) & 0xFF, fv = (uint32_t)(v >> 8) & 0xFF;
            const uint32_t top = at(iu, iv) * (256 - fu) + at(iu + 1, iv) * fu, bot = at(iu, iv + 1) * (256 - fu) + at(iu + 1, iv + 1) * fu;
            o[X] = (uint8_t)((top * (256 - fv) + bot * fv) >> 16);
        }
    }
    out.wrap();
    m.rots.push_back({&src, rot, std::move(out), g_frame});
    auto &r = m.rots.back();
    r.out.dsc.data = r.out.a.data();   // moved: the buffer is the same, the descriptor says so again
    g_mask_bytes += r.out.a.size() + r.out.x0.size() * 4 + sizeof(r);
    g_baked++;
    g_make_us += us_now() - t0, g_tot_make += us_now() - t0;
#ifdef HOST_BUILD
    if (getenv("LY_MAKELOG")) fprintf(stderr, "bake %p %d %dx%d\n", (const void *)&m, rot, r.out.w, r.out.h);
#endif
    return &r;
}

struct Item {
    uint32_t id = 0;
    bool rect = false;
    lv_area_t area{};          // what it covers, for invalidation
    uint64_t sig = 0;
    lv_image_dsc_t img{};      // its own copy, so a reveal can narrow the width
    const uint16_t *rx0 = nullptr, *rx1 = nullptr;   // the image's ink per row (Img::x0, x1)
    lv_area_t coords{};
    lv_point_t pivot{};
    int32_t scale = 256, rot = 0;
    lv_color_t col{};
    uint8_t opa = 255;
    int32_t radius = 0;
};

struct Bg {
    lv_color_t top{}, bottom{};
    bool grad = false;
    uint8_t grain = 0;         // opacity of the grain overlay, 0: none
    lv_color_t grain_col{};
    bool operator==(const Bg &o) const {
        return lv_color_eq(top, o.top) && lv_color_eq(bottom, o.bottom) && grad == o.grad && grain == o.grain && lv_color_eq(grain_col, o.grain_col);
    }
};

uint64_t mixsig(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001B3ull; }

// A word whose mask there was no memory for is drawn as nothing; it is made again (in place, so
// layouts keep pointing at it) on a later tick when no other mask was made, a few times a second.
bool revive(Mask *m) {
    if (m->is_text && g_made == 0 && g_frame >= m->retry_at) {
        const Face f = m->face;
        const int px = m->px;
        const std::string t = m->text;   // text_mask resets *m: not a reference into it
        m->retry_at = g_frame + 12;
        text_mask(f, px, t);
    }
    if (m->failed) g_fail_tick++, g_tot_fail_draw++;
    return !m->failed;
}

struct Scene {
    Bg bg;
    std::vector<Item> items;
    bool no_bake = false;   // turns change every frame (a turning camera): drawn turned, no baked copies

    void rect(uint32_t id, int x1, int y1, int x2, int y2, lv_color_t c, float opa, int radius = 0) {
        if (opa < 0.01f) return;
        Item it;
        it.id = id, it.rect = true;
        it.area = {x1, y1, x2, y2};
        it.col = c, it.opa = (uint8_t)std::min(255.f, opa * 255), it.radius = radius;
        uint64_t h = 1469598103934665603ull;
        h = mixsig(h, ((uint64_t)(uint32_t)x1 << 32) | (uint32_t)y1);
        h = mixsig(h, ((uint64_t)(uint32_t)x2 << 32) | (uint32_t)y2);
        h = mixsig(h, lv_color_to_u32(c) ^ ((uint64_t)it.opa << 32) ^ ((uint64_t)radius << 40));
        it.sig = h;
        items.push_back(it);
    }

    // One image: its pixel (pax, pay) lands on (x, y); scaled and rotated (degrees) round it.
    void image(uint32_t id, const Img &src, float pax, float pay, float x, float y, float scale, float rot, lv_color_t c, float opa,
               int visible_w = -1, Mask *owner = nullptr) {
        if (opa < 0.008f || scale < 0.01f) return;
        // At scale 1 with a turn that is not a quarter: a baked turned copy, drawn plain. A reveal
        // (a word written on) cuts the turned copy upright where the cut through the middle of the
        // word lands: a few degrees off square, for the fraction of a second it moves.
        const int r10 = ((int)lroundf(rot * 10) % 3600 + 3600) % 3600;
        if (no_bake) owner = nullptr;
        if (owner && fabsf(scale - 1) < 0.002f && r10 % 900 != 0 && (r10 < 300 || r10 > 3300)) {
            if (const Mask::Rot *b = rotated(*owner, src, r10)) {
                const float th = r10 * 3.14159265f / 1800, cs = cosf(th), sn = sinf(th);
                const float u = src.w / 2.f - pax, v = src.h / 2.f - pay;   // the image's centre, from the pivot
                int bv = -1;
                if (visible_w >= 0) bv = std::max(0, (int)lroundf(b->out.w / 2.f + (visible_w - src.w / 2.f) * cs));
                image(id, b->out, b->out.w / 2.f, b->out.h / 2.f, x + u * cs - v * sn, y + u * sn + v * cs, 1, 0, c, opa, bv);
                return;
            }
        } else if (owner && visible_w < 0 && fabsf(scale - 1) < 0.002f && r10 % 900 != 0) {
            if (const Mask::Rot *b = rotated(*owner, src, r10)) {
                const float th = r10 * 3.14159265f / 1800, cs = cosf(th), sn = sinf(th);
                const float u = src.w / 2.f - pax, v = src.h / 2.f - pay;
                image(id, b->out, b->out.w / 2.f, b->out.h / 2.f, x + u * cs - v * sn, y + u * sn + v * cs, 1, 0, c, opa);
                return;
            }
        }
        Item it;
        it.id = id;
        it.img = src.dsc;
        if (visible_w >= 0) {
            if (visible_w < 1) return;
            it.img.header.w = (uint32_t)std::min(visible_w, src.w);
        }
        const int iw = (int)it.img.header.w, ih = src.h;
        if (!src.inked() || src.bx0 >= iw) return;   // nothing to draw (yet: a reveal at its start)
        if ((int)src.x0.size() == ih) it.rx0 = src.x0.data(), it.rx1 = src.x1.data();
        // The ink's box inside the (possibly narrowed) image: what the item covers.
        const int ix0 = src.bx0, iy0 = src.by0, ix1 = std::min(src.bx1, iw), iy1 = src.by1;
        it.coords.x1 = (int32_t)lroundf(x - pax);
        it.coords.y1 = (int32_t)lroundf(y - pay);
        it.coords.x2 = it.coords.x1 + iw - 1;
        it.coords.y2 = it.coords.y1 + ih - 1;
        it.pivot = {(int32_t)lroundf(pax), (int32_t)lroundf(pay)};
        it.scale = (int32_t)lroundf(scale * 256);
        it.rot = ((int32_t)lroundf(rot * 10) % 3600 + 3600) % 3600;
        it.col = c, it.opa = (uint8_t)std::min(255.f, opa * 255);
        if (it.scale == 256 && it.rot == 0) it.area = {it.coords.x1 + ix0, it.coords.y1 + iy0, it.coords.x1 + ix1 - 1, it.coords.y1 + iy1 - 1};
        else {
            const float s = it.scale / 256.f, r = it.rot * 3.14159265f / 1800, cs = cosf(r), sn = sinf(r);
            const float px0 = it.coords.x1 + it.pivot.x, py0 = it.coords.y1 + it.pivot.y;
            float xs[4] = {(float)(ix0 - it.pivot.x), (float)(ix1 - it.pivot.x), (float)(ix0 - it.pivot.x), (float)(ix1 - it.pivot.x)};
            float ys[4] = {(float)(iy0 - it.pivot.y), (float)(iy0 - it.pivot.y), (float)(iy1 - it.pivot.y), (float)(iy1 - it.pivot.y)};
            float x1 = 1e9f, y1 = 1e9f, x2 = -1e9f, y2 = -1e9f;
            for (int k = 0; k < 4; k++) {
                float u = xs[k] * s, v = ys[k] * s, X = px0 + u * cs - v * sn, Y = py0 + u * sn + v * cs;
                x1 = std::min(x1, X), x2 = std::max(x2, X), y1 = std::min(y1, Y), y2 = std::max(y2, Y);
            }
            it.area = {(int32_t)floorf(x1) - 2, (int32_t)floorf(y1) - 2, (int32_t)ceilf(x2) + 2, (int32_t)ceilf(y2) + 2};
        }
        uint64_t h = 1469598103934665603ull;
        h = mixsig(h, (uint64_t)(uintptr_t)src.dsc.data);
        h = mixsig(h, ((uint64_t)(uint32_t)it.coords.x1 << 32) | (uint32_t)it.coords.y1);
        h = mixsig(h, ((uint64_t)(uint32_t)iw << 32) | (uint32_t)it.scale);
        h = mixsig(h, ((uint64_t)(uint32_t)it.rot << 32) | lv_color_to_u32(c));
        h = mixsig(h, it.opa);
        it.sig = h;
        items.push_back(it);
    }

    // A word (or shape) mask: anchor (ax, ay) in mask pixels on (x, y). blur 0..1 cross-fades to
    // the blurred copies; reveal 0..1 shows the mask from its left edge.
    void mask(uint32_t id, Mask *m, float ax, float ay, float x, float y, float s, float rot, lv_color_t c, float opa,
              float blur = 0, float reveal = 1) {
        if (!m || opa < 0.008f) return;
        m->used = g_frame;   // drawn this frame: evict() and make_room() keep it
        if (m->failed && !revive(m)) return;
        blur = std::clamp(blur, 0.f, 1.f);
        float o0 = 1, o1 = 0, o2 = 0;
        if (blur > 0.004f) {
            make_blur(*m, 0);
            if (blur <= 0.5f) o1 = blur * 2, o0 = 1 - o1;   // 0.5 exactly: the light copy alone (no heavy copy made)
            else { make_blur(*m, 1); o2 = (blur - 0.5f) * 2, o1 = 1 - o2, o0 = 0; }
            // A copy there was no memory for: the next one down stands in.
            if (m->blur[1].a.empty()) o1 += o2, o2 = 0;
            if (m->blur[0].a.empty()) o0 += o1, o1 = 0;
        }
        if (o0 > 0) {
            int vis = reveal >= 0.999f ? -1 : (int)lroundf(m->pad + (m->img.w - 2 * m->pad) * reveal);
            image(id * 4, m->img, ax, ay, x, y, s, rot, c, opa * o0, vis, m);
        }
        for (int l = 0; l < 2; l++) {
            float o = l == 0 ? o1 : o2;
            if (o <= 0) continue;
            const int div = m->div[l], pad = m->bpad[l];
            // The blurred copy spreads, so its peak alpha is lower: lift it a little.
            image(id * 4 + 1 + l, m->blur[l], ax / div + pad, ay / div + pad, x, y, s * div, rot, c, std::min(1.f, opa * o * 1.25f));
        }
    }
    void outline(uint32_t id, Mask *m, float ax, float ay, float x, float y, float s, float rot, lv_color_t c, float opa, float reveal = 1) {
        if (!m || opa < 0.008f) return;
        m->used = g_frame;
        if (m->failed && !revive(m)) return;
        make_outline(*m);
        if (m->outline.a.empty()) return;
        int vis = reveal >= 0.999f ? -1 : (int)lroundf(m->opad + m->pad + (m->img.w - 2 * m->pad) * reveal);
        image(id * 4 + 3, m->outline, ax + m->opad, ay + m->opad, x, y, s, rot, c, opa, vis, m);
    }
};

// ---------------------------------------------------------------- easing and time
float clamp01(float x) { return std::clamp(x, 0.f, 1.f); }
float ease_out_expo(float x) { x = clamp01(x); return x >= 1 ? 1 : 1 - powf(2, -10 * x); }
float ease_out_cubic(float x) { x = clamp01(x); return 1 - powf(1 - x, 3); }
float ease_in_cubic(float x) { x = clamp01(x); return x * x * x; }
float ease_in_out(float x) { x = clamp01(x); return x < 0.5f ? 4 * x * x * x : 1 - powf(-2 * x + 2, 3) / 2; }
float ease_out_back(float x, float k = 1.7f) { x = clamp01(x) - 1; return 1 + (k + 1) * x * x * x + k * x * x; }

int active_line(const Song &s, int32_t t, int32_t lead) {
    int a = -1;
    for (int i = 0; i < (int)s.lines.size(); i++) {
        if (s.lines[i].ms <= t + lead) a = i;
        else break;
    }
    return a;
}
// When a line has had its moment: just before the next one comes. Through a gap between lines
// (an instrumental break) it stays, so the screen keeps the last words sung, and the song's last
// line stays to the end.
int32_t line_exit(const Song &s, int i) { return i + 1 < (int)s.lines.size() ? s.lines[i + 1].ms - 380 : INT32_MAX / 2; }

// A synced line with nothing to sing: an instrumental gap's marker (no text, or only "♪" and
// punctuation). lyrics_set drops them, so the line before holds through the gap.
bool is_gap(const LyLine &l) {
    for (size_t i = 0; i < l.text.size(); i++) {
        const uint8_t c = (uint8_t)l.text[i];
        if (c == 0xE2 && i + 2 < l.text.size() && (uint8_t)l.text[i + 1] == 0x99 && (uint8_t)l.text[i + 2] >= 0xA9 && (uint8_t)l.text[i + 2] <= 0xAF) { i += 2; continue; }   // U+2669..266F, the notes
        if (c >= 0x80 || isalnum(c)) return false;
    }
    return true;
}

// ---- A song as the styles want it (lyrics_set)
// Japanese and Chinese: no spaces between words, so a line came as one "word" too wide for any
// layout. Their characters (and kana) become units of their own, joined with no space (LyWord::join).
bool is_cjk(uint32_t c) {
    return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x31F0 && c <= 0x31FF) || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF66 && c <= 0xFF9F) || (c >= 0x20000 && c <= 0x2FFFF);
}
// Never the start of a unit (Japanese line breaking: small kana, the long vowel mark, closing marks
// and punctuation stay with the character before).
bool no_start(uint32_t c) {
    static const char32_t list[] = U"ぁぃぅぇぉっゃゅょゎゕゖァィゥェォッャュョヮヵヶーゝゞヽヾ々〜～…‥、。，．・：；！？」』）】〕〉》｝,.!?:;)]}\"'";
    if (c >= 0x31F0 && c <= 0x31FF) return true;
    for (char32_t x : list) if (x && x == c) return true;
    return false;
}
// Opening marks go with the character after.
bool opener(uint32_t c) { return c == 0x300C || c == 0x300E || c == 0xFF08 || c == 0x3010 || c == 0x3014 || c == 0x3008 || c == 0x300A || c == 0xFF5B || c == '"' || c == '\''; }

void split_cjk(LyLine &l) {
    std::vector<LyWord> out;
    for (size_t wi = 0; wi < l.words.size(); wi++) {
        const LyWord &w = l.words[wi];
        bool any = false;
        for (size_t i = 0; i < w.text.size() && !any;) any = is_cjk(utf8_next(w.text, i));
        if (!any) { out.push_back(w); continue; }
        std::vector<std::string> units;
        std::string cur, pending;
        int kind = 0;   // the unit being built: 1 a CJK character, 2 a run of anything else
        for (size_t i = 0; i < w.text.size();) {
            const size_t i0 = i;
            const uint32_t c = utf8_next(w.text, i);
            const std::string ch = w.text.substr(i0, i - i0);
            if (!cur.empty() && no_start(c)) { cur += ch; continue; }
            if (opener(c)) { pending += ch; continue; }
            if (is_cjk(c) || kind != 2) {
                if (!cur.empty()) units.push_back(cur);
                cur = pending + ch, pending.clear(), kind = is_cjk(c) ? 1 : 2;
            } else cur += ch;
        }
        cur += pending;
        if (!cur.empty()) units.push_back(cur);
        // The word's time spread over its units, up to the next word of the same singers (or the
        // line's end).
        size_t nx = wi + 1;
        while (nx < l.words.size() && l.words[nx].bg != w.bg) nx++;
        const int32_t t1 = nx < l.words.size() ? l.words[nx].ms : l.end;
        const int32_t span = std::max<int32_t>(0, t1 - w.ms);
        for (size_t u = 0; u < units.size(); u++) {
            LyWord x = w;
            x.text = units[u];
            x.ms = w.ms + (int32_t)((int64_t)span * (int64_t)u / (int64_t)units.size());
            x.join = u > 0 || w.join;
            out.push_back(std::move(x));
        }
    }
    l.words = std::move(out);
}

// Words in brackets are the background singers', sung at once with the lead: marked (LyWord::bg),
// brackets dropped (each style sets them apart its own way).
// Punctuation only (what follows a closing bracket: "(baby),").
bool all_punct(const std::string &s) {
    for (size_t i = 0; i < s.size();) {
        const uint32_t c = utf8_next(s, i);
        if (c < 0x80 ? !ispunct((int)c) : !(c == 0x3001 || c == 0x3002 || c == 0xFF01 || c == 0xFF0C || c == 0xFF1F || c == 0x2026 || c == 0x301C || c == 0xFF5E)) return false;
    }
    return true;
}

void mark_bg(LyLine &l) {
    int depth = 0;
    std::vector<LyWord> out;
    for (LyWord &w : l.words) {
        std::string t, tail;
        bool bg = false, seen = false, shut = false;
        for (size_t i = 0; i < w.text.size();) {
            const size_t i0 = i;
            const uint32_t c = utf8_next(w.text, i);
            if (c == '(' || c == 0xFF08) { depth++; continue; }
            if (c == ')' || c == 0xFF09) { depth = std::max(0, depth - 1), shut |= bg && depth == 0; continue; }
            if (!seen) bg = depth > 0, seen = true;
            (shut ? tail : t).append(w.text, i0, i - i0);
        }
        // "Baby (baby), got me": the comma is the lead's, after "Baby" (dropped if no lead word is
        // just before). Anything else after the bracket stays with the word.
        if (!tail.empty()) {
            if (!all_punct(tail)) t += tail;
            else if (!out.empty() && !out.back().bg && !all_punct(std::string(1, out.back().text.back()))) out.back().text += tail;
        }
        if (t.empty()) continue;   // a bracket on its own
        w.text = std::move(t), w.bg = bg;
        out.push_back(std::move(w));
    }
    l.words = std::move(out);
    int n = 0;
    for (const LyWord &w : l.words) n += w.bg;
    l.bgs = n == 0 ? 0 : n == (int)l.words.size() ? 2 : 1;
}

void prepare(Song &s) {
    for (LyLine &l : s.lines) mark_bg(l), split_cjk(l);
    if (s.state == "synced") {
        auto &v = s.lines;
        // A line all in brackets that starts before the line before it ends is that line's echo
        // ("I'm just calling back to let you know" / "(Back to let you know)"): its words join that
        // line as background words, shown with it, instead of taking the screen from it.
        for (size_t i = 1; i < v.size(); i++) {
            LyLine &e = v[i], &p = v[i - 1];
            if (e.bgs != 2 || e.words.empty() || p.words.empty() || p.bgs == 2 || is_gap(p) || e.ms >= p.end) continue;
            for (LyWord &w : e.words) p.words.push_back(std::move(w));
            p.bgs = 1, p.text += " " + e.text;
            e.words.clear();
        }
        // Gap markers go: the line before them then holds through the gap.
        v.erase(std::remove_if(v.begin(), v.end(), [](const LyLine &l) { return l.words.empty() || is_gap(l); }), v.end());
    }
}
// Word k of line l set apart as a background word: its line has lead words too (a line all in
// brackets is laid out whole, and only drawn quieter).
inline bool apart(const LyLine &l, int k) { return l.bgs == 1 && l.words[k].bg; }
// The words a style lays out as the line's: all but those set apart.
std::vector<int> lead_idx(const LyLine &l) {
    std::vector<int> v;
    for (int k = 0; k < (int)l.words.size(); k++) if (!apart(l, k)) v.push_back(k);
    return v;
}
// The line's last lead word (Soft's swash goes under it, Paper holds its card on it).
int last_lead(const LyLine &l) {
    int last = (int)l.words.size() - 1;
    while (last > 0 && apart(l, last)) last--;
    return last;
}

// How long a word is held, as emphasis 0..1: a word sung over 380 ms starts to count, over ~1 s is
// fully held. The word's time runs to the next word, or the line's end for the last one.
// How long word k is sung: till the next word of the same singers (the lead holds a word while the
// background singers answer it).
int32_t word_dur(const LyLine &l, int k) {
    int j = k + 1;
    while (j < (int)l.words.size() && l.words[j].bg != l.words[k].bg) j++;
    const int32_t next = j < (int)l.words.size() ? l.words[j].ms : std::max(l.end, l.words[k].ms + 300);
    return std::max<int32_t>(0, next - l.words[k].ms);
}
float emph(const LyLine &l, int k) { return std::clamp((word_dur(l, k) - 380) / 620.f, 0.f, 1.f); }
// A held word's swell at t, 0..emph: grows through the hold and eases back once the next word
// comes (a word sung briefly: 0 throughout).
float held(const LyLine &l, int k, int32_t t) {
    const float e = emph(l, k);
    const int32_t t0 = l.words[k].ms, t1 = t0 + word_dur(l, k);
    if (e <= 0 || t < t0) return 0;
    if (t < t1) return e * ease_out_cubic((t - t0) / std::min(700.f, (float)(t1 - t0)));
    return e * (1 - ease_in_out((t - t1) / 280.f));
}

// ---------------------------------------------------------------- layout
struct WPos { Mask *m; float x, y; float s = 1, rot = 0; int treat = 0; };   // x, y: the word's centre
// touched: the tick a style last used it. mode, focus: Brutal's camera (style_brutal).
struct Layout { int px = 0; std::vector<WPos> w; float top = 0, bottom = 0; int mode = 0, focus = -1; float focus_e = 0; mutable uint32_t touched = g_frame; };

// A kept layout, marked used this tick (lyrics_tick drops the ones no style asked for).
template <class M> typename M::iterator find_layout(M &m, int key) {
    auto it = m.find(key);
    if (it != m.end()) it->second.touched = g_frame;
    return it;
}

std::string strip_punct(const std::string &w) {
    std::string out;
    for (size_t i = 0; i < w.size(); i++) {
        char c = w[i];
        if (c == ',' || c == '.' || c == ';' || c == ':' || c == '"' || c == '(' || c == ')') continue;
        out += c;
    }
    return out.empty() ? w : out;
}
std::string upper(std::string s) { for (auto &c : s) if (c >= 'a' && c <= 'z') c -= 32; return s; }
std::string lower(std::string s) { for (auto &c : s) if (c >= 'A' && c <= 'Z') c += 32; return s; }

// Centre the line's words in at most `rows` rows of `maxw`, the biggest size from px_max down
// that fits. Anchors are the word's middle at about half its x-height.
// grow: per word, its size against the line's (held words set bigger: as cheap as any other word).
// join: per word, no space before it (a CJK run's units).
// The narrowest wrap width, at most maxw, that keeps words (advances, spaces before them) in as few
// rows as maxw does: rows of even length. For lines with CJK runs, whose one-character units
// otherwise leave a character alone on the last row.
float balanced_width(const std::vector<float> &adv, const std::vector<float> &sp, float maxw) {
    auto rows = [&](float w) {
        int r = 1;
        float x = 0;
        for (size_t i = 0; i < adv.size(); i++) {
            if (x > 0 && x + sp[i] + adv[i] > w) r++, x = adv[i];
            else x += (x > 0 ? sp[i] : 0) + adv[i];
        }
        return r;
    };
    const int r0 = rows(maxw);
    if (r0 < 2) return maxw;
    float lo = 0, hi = maxw;
    for (int it = 0; it < 24; it++) {
        const float mid = (lo + hi) / 2;
        (rows(mid) <= r0 ? hi : lo) = mid;
    }
    return std::min(maxw, ceilf(hi));
}

Layout layout_centered(const std::vector<std::string> &words, Face f, int px_max, int px_min, int maxw, int rows_max, float pitch,
                       float cy, int screen_w, int max_h = 100000, const std::vector<float> *grow = nullptr, const std::vector<char> *join = nullptr) {
    Layout L;
    std::vector<int> w100(words.size());
    float gmax = 1;
    auto g = [&](size_t i) { return grow && i < grow->size() ? (*grow)[i] : 1.f; };
    auto jn = [&](size_t i) { return join && i < join->size() && (*join)[i]; };
    for (size_t i = 0; i < words.size(); i++) w100[i] = (int)(text_width(f, 100, words[i]) * g(i)), gmax = std::max(gmax, g(i));
    pitch *= gmax;
    const int sp100 = text_width(f, 100, " ");
    int px = px_max;
    for (; px > px_min; px -= 4) {
        int rows = 1, x = 0;
        bool ok = true;
        for (size_t i = 0; i < words.size(); i++) {
            int ww = w100[i] * px / 100, sp = jn(i) ? 0 : sp100 * px / 100;
            if (ww > maxw) { ok = false; break; }
            if (x && x + sp + ww > maxw) rows++, x = ww;
            else x += (x ? sp : 0) + ww;
        }
        // and the rows' ink in max_h: three rows of 264 px caps ran off a 720 px screen
        if (ok && rows <= rows_max && (rows - 1) * px * pitch + px * 0.95f <= max_h) break;
    }
    px = std::max(px, px_min);
    L.px = px;
    const int sp = sp100 * px / 100;
    std::vector<std::vector<int>> rows(1);
    std::vector<int> rw(1, 0);
    std::vector<Mask *> ms(words.size());
    for (size_t i = 0; i < words.size(); i++) ms[i] = text_mask(f, g(i) > 1 ? (int)(px * g(i)) / 4 * 4 : px, words[i]);
    int wrap = maxw;
    if (join && std::any_of(join->begin(), join->end(), [](char c) { return c; })) {
        std::vector<float> a(words.size()), s(words.size());
        for (size_t i = 0; i < words.size(); i++) a[i] = ms[i]->adv, s[i] = jn(i) ? 0 : sp;
        wrap = (int)balanced_width(a, s, maxw);
    }
    for (size_t i = 0; i < words.size(); i++) {
        int ww = ms[i]->adv, s = jn(i) ? 0 : sp;
        if (rw.back() && rw.back() + s + ww > wrap) rows.push_back({}), rw.push_back(0);
        rw.back() += (rw.back() ? s : 0) + ww;
        rows.back().push_back((int)i);
    }
    const float step = px * pitch;
    const float y0 = cy - step * (rows.size() - 1) / 2;
    L.w.resize(words.size());
    for (size_t r = 0; r < rows.size(); r++) {
        float x = (screen_w - rw[r]) / 2.f;
        for (size_t j = 0; j < rows[r].size(); j++) {
            const int i = rows[r][j];
            if (j && !jn(i)) x += sp;
            L.w[i] = {ms[i], x + ms[i]->adv / 2.f, y0 + r * step};
            x += ms[i]->adv;
        }
    }
    L.top = y0 - px * 0.6f, L.bottom = y0 + step * (rows.size() - 1) + px * 0.6f;
    return L;
}
// The anchor in a word mask matching WPos's centre.
inline float ax_of(const Mask *m) { return m->pad + m->adv / 2.f; }
inline float ay_of(const Mask *m) { return m->base - m->px * 0.36f; }

// A layout of some of a line's words (idx: which, in order) as one indexed like the whole line.
Layout scatter(Layout part, const std::vector<int> &idx, size_t n) {
    Layout L = part;
    L.w.assign(n, WPos{nullptr, 0, 0});
    for (size_t j = 0; j < idx.size() && j < part.w.size(); j++) L.w[idx[j]] = part.w[j];
    return L;
}

// ---- Background vocals (LyWord::bg): sung at once with the lead, so shown with it, quieter. Each
// style lays out the lead words as before; place_bg then sets the words apart in a smaller row (or
// two) under the lead's ink, centred, and moves both to centre the pair on cy, inside [lo, hi].
// base: the style draws words by their baseline (else by ay_of). xf: the style's text treatment.
template <class X>
void place_bg(Layout &L, const LyLine &l, Face f, int px, int W, int maxw, float cy, float lo, float hi, bool base, X &&xf) {
    auto anchor = [&](const Mask *m) { return base ? (float)m->base : ay_of(m); };
    float top = 1e9f, bot = -1e9f;
    for (int k = 0; k < (int)l.words.size(); k++) {
        if (apart(l, k) || !L.w[k].m) continue;
        const WPos &p = L.w[k];
        if (p.m->ink_bot <= p.m->ink_top) continue;
        top = std::min(top, p.y + (p.m->ink_top - anchor(p.m)) * p.s), bot = std::max(bot, p.y + (p.m->ink_bot - anchor(p.m)) * p.s);
    }
    if (top > bot) top = bot = cy;
    // The rows: words as they fit in maxw.
    const int sp = text_width(f, px, " ");
    std::vector<std::vector<int>> rows(1);
    std::vector<float> rw(1, 0);
    for (int k = 0; k < (int)l.words.size(); k++) {
        if (!apart(l, k)) continue;
        Mask *m = text_mask(f, px, xf(l.words[k].text));
        const float s = rw.back() > 0 && !l.words[k].join ? sp : 0;
        if (rw.back() > 0 && rw.back() + s + m->adv > maxw) rows.push_back({}), rw.push_back(0);
        L.w[k] = {m, rw.back() + (rw.back() > 0 && !l.words[k].join ? sp : 0) + m->adv / 2.f, 0};
        rw.back() = L.w[k].x + m->adv / 2.f;
        rows.back().push_back(k);
    }
    const float gap = px * 0.5f, pitch = px * 1.08f, height = gap + pitch * rows.size();
    float shift = cy - (top + bot + height) / 2;
    shift = std::min(shift, hi - (bot + height));   // the rows on screen first, then the lead's top
    shift = std::max(shift, lo - top);
    for (int k = 0; k < (int)l.words.size(); k++) if (!apart(l, k) && L.w[k].m) L.w[k].y += shift;
    for (size_t r = 0; r < rows.size(); r++) {
        const float row_top = bot + shift + gap + r * pitch;   // the row's cap height starts here
        for (int k : rows[r]) L.w[k].x += (W - rw[r]) / 2.f, L.w[k].y = row_top + (base ? 0.72f : 0.36f) * px;
    }
}

// The layout of a line still to come, built ahead (see NotYet): null until all its words are
// made, one a tick. Kept (touched) from then on, so the line's first frame makes nothing.
template <class M, class F> const Layout *ahead(M &m, int key, F &&build) {
    auto it = find_layout(m, key);
    if (it != m.end()) return &it->second;
    if (g_made || g_baked) return nullptr;
    try {
        Layout L;
        {
            Ahead on;
            L = build();
        }
        return &m.emplace(key, std::move(L)).first->second;
    } catch (const NotYet &) { return nullptr; }
}
// Then its words' blurred copies (levels 0..levels-1), one a tick.
void ahead_blur(const Layout *L, int levels) {
    if (!L) return;
    for (const WPos &w : L->w)
        for (int l = 0; l < levels; l++) {
            if (g_made || g_baked) return;
            if (!w.m->failed && w.m->blur[l].a.empty()) { make_blur(*w.m, l); return; }   // one try a tick, made or not
        }
}

// ---------------------------------------------------------------- camera
// A camera over a style's page (Brutal): the world point at the screen's centre, its zoom and its
// turn (degrees, clockwise). Each part eases on its own from wherever it is to a new aim, so an aim
// changed mid-move starts from what is on screen. A turn eases in and out and pulls back through
// the middle: the frames mid-turn draw every word turned, smaller costs less.
struct Cam { float x = 0, y = 0, z = 1, th = 0; };
struct Ease {
    float from = 0, to = 0, p = 1, dur = 0.3f;
    bool io = false;   // in-out, else out (expo)
    float v() const { return p >= 1 ? to : from + (to - from) * (io ? ease_in_out(p) : ease_out_expo(p)); }
    void aim(float t, float d, bool inout = false) { if (t == to) return; from = v(), to = t, p = 0, dur = d, io = inout; }
    void cut(float t) { from = to = t, p = 1; }
    void step(float dt) { if (p < 1) p = std::min(1.f, p + dt / dur); }
};
struct CamRig {
    Ease x, y, z, th;
    void cut(const Cam &c) { x.cut(c.x), y.cut(c.y), z.cut(c.z), th.cut(c.th); }
    void aim(const Cam &c, float dur = 0.34f) { x.aim(c.x, dur), y.aim(c.y, dur), z.aim(c.z, dur * 1.2f), th.aim(c.th, 0.56f, true); }
    void step(float dt) { x.step(dt), y.step(dt), z.step(dt), th.step(dt); }
    bool moving() const { return x.p < 1 || y.p < 1 || z.p < 1 || th.p < 1; }
    Cam get() const {
        const float dip = th.p < 1 ? 1 - 0.4f * sinf(3.14159265f * th.p) : 1;
        return {x.v(), y.v(), z.v() * dip, th.v()};
    }
};
// World -> screen for one frame. At rest on a whole quarter turn and zoom 1 the camera sits on whole
// pixels, so words keep their places relative to each other as it pans, and draw as plain (or
// quarter-turned) copies.
struct View {
    float cx, cy, ox, oy, z, th, cs, sn;
    bool square;   // a whole quarter turn: rectangles stay upright rectangles
    View(const Cam &c, int W, int H) {
        z = fabsf(c.z - 1) < 0.002f ? 1 : c.z;
        const float q = c.th / 90, qr = roundf(q);
        square = fabsf(q - qr) < 0.002f;
        if (square) {
            static const float C[] = {1, 0, -1, 0}, Sn[] = {0, 1, 0, -1};
            const int k = ((int)qr % 4 + 4) % 4;
            cs = C[k], sn = Sn[k], th = k * 90.f;
        } else th = c.th, cs = cosf(th * 3.14159265f / 180), sn = sinf(th * 3.14159265f / 180);
        cx = c.x, cy = c.y, ox = W / 2.f, oy = H / 2.f;
        if (z == 1 && square) cx = roundf(cx), cy = roundf(cy), ox = roundf(ox), oy = roundf(oy);
    }
    void map(float x, float y, float &X, float &Y) const {
        const float dx = x - cx, dy = y - cy;
        X = ox + z * (cs * dx - sn * dy), Y = oy + z * (sn * dx + cs * dy);
    }
};

// ---------------------------------------------------------------- engine
struct Engine {
    Song song;
    LyStyle style = LyStyle::Classic;
    lv_color_t cover = lv_color_hex(0x535353);
    Bg bg, prev_bg;
    std::vector<Item> items;
    struct Prev { uint32_t id; uint64_t sig; lv_area_t area; };
    std::vector<Prev> prev, cur;       // the last tick's items by id (sorted), and this tick's
    bool full = true;
    int32_t t = 0, last_t = INT32_MIN;
    uint32_t last_tick = 0;
    float dt = 1 / 30.f;
    std::map<int, Layout> layouts;     // per line, for the current style
    std::map<int, Layout> cards;       // Paper: per card (line * 64 + card)
    // Classic: every line's place in the column
    // pos: a word's centre x and baseline from the line's top; px: its size (background words smaller)
    struct CLine { float y, h; std::vector<std::pair<float, float>> pos; std::vector<std::string> text; std::vector<uint8_t> px; };
    std::vector<CLine> col;
    float col_h = 0, scroll = 0, scroll_v = 0;
    bool scroll_init = false;
    // Brutal: the block behind the word sung (in the world), and the camera
    float bx = 0, by = 0, bw = 0, bh = 0;
    int block_line = -1;
    CamRig cam;
    int cam_line = -1;
    LyStats stats{}, acc{}, drawn{};   // acc: the frame being drawn; drawn: the last one
};

void reset_style_state(Engine &E) {
    E.layouts.clear();
    E.cards.clear();
    E.col.clear();
    E.scroll_init = false;
    E.block_line = -1;
    E.cam_line = -1;
    E.full = true;
}

lv_color_t white() { return lv_color_white(); }
lv_color_t black() { return lv_color_black(); }

// ---- contrast (WCAG 2): every word must read on what is behind it, whatever the cover's colour.
float luminance(lv_color_t c) {
    static float lin[256];   // sRGB channel to linear light: built once, scenes ask thousands of times a second
    static bool built = false;
    if (!built) {
        for (int v = 0; v < 256; v++) { float x = v / 255.f; lin[v] = x <= 0.04045f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f); }
        built = true;
    }
    return 0.2126f * lin[c.red] + 0.7152f * lin[c.green] + 0.0722f * lin[c.blue];
}
float contrast(lv_color_t a, lv_color_t b) {
    float la = luminance(a), lb = luminance(b);
    if (la < lb) std::swap(la, lb);
    return (la + 0.05f) / (lb + 0.05f);
}
// Text for words, dimmed lines and decoration. Lyrics are display type (60 px and up), where
// WCAG asks 3:1; words get the 4.5:1 of body text, so a glance across the room reads them.
constexpr float READ = 4.5f, DIM = 2.6f, DECOR = 1.5f;

// fg as close to itself as reads on every one of bgs: mixed toward white or black, whichever end
// is further from the backgrounds, until it reaches `min`.
struct ColorMemo {   // readable() and backdrop() answers: the same few questions every frame
    std::map<std::array<uint32_t, 6>, lv_color_t> m;
    bool get(const std::array<uint32_t, 6> &k, lv_color_t &out) { auto it = m.find(k); if (it == m.end()) return false; out = it->second; return true; }
    lv_color_t put(const std::array<uint32_t, 6> &k, lv_color_t c) { if (m.size() > 512) m.clear(); m[k] = c; return c; }
};
inline uint32_t rgb(lv_color_t c) { return (uint32_t)c.red << 16 | (uint32_t)c.green << 8 | c.blue; }
lv_color_t readable_(lv_color_t fg, std::initializer_list<lv_color_t> bgs, float min);
lv_color_t readable(lv_color_t fg, std::initializer_list<lv_color_t> bgs, float min = READ) {
    static ColorMemo memo;
    std::array<uint32_t, 6> k{rgb(fg), (uint32_t)(min * 1000), 0xFF000000u, 0xFF000000u, 0xFF000000u, (uint32_t)bgs.size()};
    int i = 2;
    for (auto b : bgs) if (i < 5) k[i++] = rgb(b);
    lv_color_t out;
    if (bgs.size() <= 3 && memo.get(k, out)) return out;
    out = readable_(fg, bgs, min);
    return bgs.size() <= 3 ? memo.put(k, out) : out;
}
lv_color_t readable_(lv_color_t fg, std::initializer_list<lv_color_t> bgs, float min) {
    auto worst = [&](lv_color_t c) { float w = 99; for (auto b : bgs) w = std::min(w, contrast(c, b)); return w; };
    if (worst(fg) >= min) return fg;
    const lv_color_t to = worst(white()) >= worst(black()) ? white() : black();
    for (int i = 1; i <= 20; i++) {
        lv_color_t c = mix(to, fg, i / 20.f);
        if (worst(c) >= min) return c;
    }
    return to;
}
lv_color_t readable(lv_color_t fg, lv_color_t bg, float min = READ) { return readable(fg, {bg}, min); }

// The background moved instead, keeping its hue: darker under light text, lighter under dark. At
// most `most` of the way to black or white; the text gives way after that (readable()).
lv_color_t backdrop_(lv_color_t bg, lv_color_t fg, float min, float most);
lv_color_t backdrop(lv_color_t bg, lv_color_t fg, float min = READ, float most = 0.45f) {
    static ColorMemo memo;
    std::array<uint32_t, 6> k{rgb(bg), rgb(fg), (uint32_t)(min * 1000), (uint32_t)(most * 1000), 0, 0};
    lv_color_t out;
    if (memo.get(k, out)) return out;
    return memo.put(k, backdrop_(bg, fg, min, most));
}
lv_color_t backdrop_(lv_color_t bg, lv_color_t fg, float min, float most) {
    if (contrast(fg, bg) >= min) return bg;
    const lv_color_t to = luminance(fg) > luminance(bg) ? black() : white();
    for (int i = 1; i <= 20; i++) {
        lv_color_t c = mix(to, bg, most * i / 20.f);
        if (contrast(fg, c) >= min) return c;
    }
    return mix(to, bg, most);
}

void dots(Scene &S, int32_t t, float cx, float cy, lv_color_t c, float alpha = 1) {
    for (int i = 0; i < 3; i++) {
        float o = 0.35f + 0.65f * (0.5f + 0.5f * sinf(t * 0.005f - i * 0.9f));
        int x = (int)cx + (i - 1) * 40, y = (int)cy;
        S.rect(0xD0700 + i, x - 9, y - 9, x + 9, y + 9, c, o * alpha, LV_RADIUS_CIRCLE);
    }
}

// The next line with words after line a (a may be -1), or -1.
int next_line(const Song &s, int a) {
    for (int i = std::max(0, a + 1); i < (int)s.lines.size(); i++) if (!s.lines[i].words.empty()) return i;
    return -1;
}

// ---- Before the first line: no loader, but a little of the style's own motion, quiet enough to
// sit behind the intro. It gives way over the 350 ms before the first line comes (lead: the
// style's lead in active_line); 1 = fully there.
float intro_left(const Song &s, int32_t t, int32_t lead) { return s.lines.empty() ? 1 : clamp01((s.lines[0].ms - lead - t) / 350.f); }

// Out-of-focus lights drifting up through the colour, the blur the words bloom out of (Bloom,
// Mix): five faint soft discs, each fading in and out over its own 9-16 s, then coming back
// somewhere else. (One big soft glow banded into rings in RGB565: a disc's soft edge is narrow.)
// They step 12.5 times a second, ~1 px a step: moving every frame, the five kept the Tab5 drawing
// at 80 fps, 40% of its time, for something meant to sit in the background.
void idle_bokeh(Scene &S, int32_t t, int W, int H, lv_color_t c, float f) {
    t -= t % 80;
    for (int i = 0; i < 5; i++) {
        Mask *m = shape_mask(DISC, 0, 0.25f + 0.1f * (i % 3));   // three sizes, three masks
        const int32_t per = 9000 + i * 1700, u = (t + i * 2300) % per;
        const uint32_t life = (uint32_t)((t + i * 2300) / per) * 8 + i;
        const float p = u / (float)per;
        const float x = W * (0.12f + 0.76f * hash01(life, 31)) + 14 * sinf(p * 6.2831853f), y = H * (0.66f - 0.36f * hash01(life, 32)) - 120 * p;
        S.mask(0xD0800 + i, m, m->img.w / 2.f, m->img.h / 2.f, roundf(x), roundf(y), 1, 0, c, (0.07f + 0.08f * hash01(life, 33)) * sinf(p * 3.14159265f) * f);
    }
}

// A block cursor, blinking like a terminal's while it waits for the first word (Brutal's block;
// Mix borrows it), solid once the first line is close.
void idle_cursor(Scene &S, uint32_t id, int32_t t, int cx, int cy, int w, int h, lv_color_t c, float f) {
    if (f >= 1 && (t / 530) % 2) return;
    S.rect(id, cx - w / 2, cy - h / 2, cx - w / 2 + w - 1, cy - h / 2 + h - 1, c, 1);
}

// ---- Classic: Spotify's own lyrics view
void style_classic(Engine &E, Scene &S, int W, int H) {
    const Song &s = E.song;
    Hsv c = to_hsv(E.cover);
    const lv_color_t bg = backdrop(c.s < 0.12f ? lv_color_hex(0x4A4A4A) : hsv(c.h, std::clamp(c.s, 0.35f, 0.7f), 0.46f), white());
    S.bg.top = S.bg.bottom = bg;
    const Face F = FIG;
    const int px = 60, x0 = 104, maxw = W - 2 * x0;
    const float lh = px * 1.24f, gap = 20;
    if (E.col.empty()) {   // lay out the whole column (widths only; masks are made when on screen)
        float y = 0;
        for (const LyLine &l : s.lines) {
            Engine::CLine cl;
            cl.y = y;
            const size_t n = l.words.size();
            cl.pos.assign(n, {0.f, 0.f}), cl.text.assign(n, std::string()), cl.px.assign(n, (uint8_t)px);
            // The lead's rows, then the background singers' (in brackets) in a smaller row under
            // them; a line all in brackets is set smaller.
            float h = 0;
            for (int pass = 0; pass < 2; pass++) {
                const int wpx = pass == 1 ? 42 : l.bgs == 2 ? 44 : px, wsp = text_width(F, wpx, " ");
                const float wlh = wpx * 1.24f;
                float x = 0;
                int rows = 0;
                for (size_t k = 0; k < n; k++) {
                    if (apart(l, (int)k) != (pass == 1)) continue;
                    const LyWord &w = l.words[k];
                    int ww = text_width(F, wpx, w.text);
                    if (w.join && x > 0) x -= wsp;   // a CJK run's unit: no space before
                    if (!rows || (x > 0 && x + wsp + ww > maxw)) rows++, x = 0;
                    cl.pos[k] = {x + ww / 2.f, h + (pass == 1 ? 6 : 0) + (rows - 1) * wlh + wpx};
                    cl.text[k] = w.text, cl.px[k] = (uint8_t)wpx;
                    x += ww + wsp;
                }
                if (rows) h += (pass == 1 ? 6 : 0) + rows * wlh;
            }
            cl.h = l.words.empty() ? 40 : h;
            y += cl.h + gap;
            E.col.push_back(cl);
        }
        E.col_h = y;
    }
    const bool plain = s.state == "plain";
    int a = plain ? -1 : active_line(s, E.t, 150);
    float target;
    if (plain) target = s.dur > 0 ? std::clamp((float)E.t / s.dur, 0.f, 1.f) * std::max(0.f, E.col_h - H * 0.5f) - 120 : -120;
    else target = a < 0 ? -200 : E.col[a].y - 196;
    if (!E.scroll_init || fabsf(target - E.scroll) > H * 2) E.scroll = target, E.scroll_v = 0, E.scroll_init = true;
    const float w0 = 11, dt = std::min(E.dt, 0.05f);
    E.scroll_v += (-2 * w0 * E.scroll_v - w0 * w0 * (E.scroll - target)) * dt;
    E.scroll += E.scroll_v * dt;
    if (fabsf(E.scroll - target) < 0.4f && fabsf(E.scroll_v) < 3) E.scroll = target, E.scroll_v = 0;
    const float scroll = roundf(E.scroll);
    const lv_color_t sung = readable(white(), bg), future = readable(mix(black(), bg, 0.58f), bg, DIM), past = readable(mix(white(), bg, 0.72f), bg, DIM);
    for (int i = 0; i < (int)s.lines.size(); i++) {
        const Engine::CLine &cl = E.col[i];
        float top = cl.y - scroll + 60;
        if (top + cl.h < -20 || top > H + 20) continue;
        const LyLine &l = s.lines[i];
        if (l.words.empty()) {   // a break between verses (plain lyrics: synced ones lose their gaps in lyrics_set)
            for (int k = 0; k < 3; k++) S.rect(0xC00000 + i * 4 + k, x0 + 31 + k * 40 - 9, (int)top + 11, x0 + 31 + k * 40 + 9, (int)top + 29, i < a ? past : future, 1, LV_RADIUS_CIRCLE);
            continue;
        }
        for (size_t k = 0; k < l.words.size(); k++) {
            Mask *m = text_mask(F, cl.px[k], l.words[k].text);
            lv_color_t col;
            if (plain) col = sung;
            else if (i < a) col = past;
            else if (i > a) col = future;
            else col = mix(sung, future, clamp01((E.t - l.words[k].ms + 60) / 140.f));
            if (l.words[k].bg) col = readable(mix(col, bg, 0.7f), bg, DIM);   // the background singers: quieter
            float sc = i == a ? 1 + 0.09f * held(l, (int)k, E.t) : 1;   // a held word swells from its baseline
            if (sc < 1.004f) sc = 1;
            S.mask(0x10000 + i * 64 + (uint32_t)k, m, ax_of(m), m->base, x0 + cl.pos[k].first, top + cl.pos[k].second, sc, 0, col, 1);
        }
    }
}

// ---- Bloom: white words blooming out of a blur on a vivid colour
Layout bloom_layout(const Song &s, int i, int W, int H) {
    const LyLine &l = s.lines[i];
    const std::vector<int> idx = lead_idx(l);
    std::vector<std::string> ws;
    std::vector<float> grow;
    std::vector<char> join;
    for (int k : idx) ws.push_back(strip_punct(l.words[k].text)), grow.push_back(1 + 0.16f * emph(l, k)), join.push_back(l.words[k].join);   // held words, bigger
    // A line all in brackets: smaller. One with some: room under it for them (place_bg).
    const float sz = l.bgs == 2 ? 0.62f : 1;
    const int pmax = (int)((ws.size() <= 2 ? 260 : ws.size() <= 4 ? 200 : 168) * sz) / 4 * 4;
    Layout L = scatter(layout_centered(ws, FIG, pmax, 60, W - 120, ws.size() <= 4 ? 2 : 3, 0.94f, H / 2.f, W, H - 90 - (l.bgs == 1 ? 170 : 0), &grow, &join), idx, l.words.size());
    // A line of one or two words leans a little.
    if (ws.size() <= 2) for (int k : idx) L.w[k].rot = (fnv(l.text.data(), l.text.size()) & 1) ? -6.f : 5.f;
    if (l.bgs == 1) place_bg(L, l, FIG, std::max(52, L.px * 45 / 100 / 4 * 4), W, W - 160, H / 2.f, 50, H - 40, false, strip_punct);
    return L;
}

void style_bloom(Engine &E, Scene &S, int W, int H) {
    const Song &s = E.song;
    Hsv c = to_hsv(E.cover);
    lv_color_t bg = c.s < 0.12f ? lv_color_hex(0xE8337A) : hsv(c.h, std::max(0.72f, c.s), 0.9f);
    // White type on the cover's colour, the gradient's light end darkened until white reads on it.
    S.bg.top = backdrop(mix(bg, white(), 0.9f), white()), S.bg.bottom = mix(bg, black(), 0.88f), S.bg.grad = true;
    const lv_color_t ink = readable(white(), {S.bg.top, S.bg.bottom});
    const int a = active_line(s, E.t, 80);
    if (a < 0) idle_bokeh(S, E.t, W, H, ink, intro_left(s, E.t, 80));
    for (int i = std::max(0, a - 1); i <= a; i++) {
        const LyLine &l = s.lines[i];
        if (l.words.empty()) continue;
        const int32_t ex = line_exit(s, i);
        const float q = clamp01((E.t - ex) / 420.f);
        if (q >= 1) continue;
        auto it = find_layout(E.layouts, i);
        if (it == E.layouts.end()) it = E.layouts.emplace(i, bloom_layout(s, i, W, H)).first;
        const Layout &L = it->second;
        const float qe = ease_in_cubic(q);
        for (size_t k = 0; k < l.words.size(); k++) {
            const float d = (float)(E.t - l.words[k].ms + 60);
            if (d < 0) continue;
            // In: out of a blur, settling from 1.32x (the size settles in ~200 ms, the blur in ~360).
            // Out: a fade drifting up by whole pixels, plain copies; through the blur it drew the
            // whole line through the slow upscaled path at once, the line change's 100+ ms frames.
            const float e = ease_out_expo(d / 560.f), es = ease_out_expo(d / 320.f);
            // Background words (in brackets): the same bloom, quieter.
            float blur = (1 - e) * 1.0f, sc = 1.32f - 0.32f * es, opa = clamp01(d / 150.f) * (1 - q) * (l.words[k].bg ? 0.62f : 1);
            // The expo tail is sub-pixel for its last ~200 ms but drew turned and blurred layers:
            // at rest as soon as the difference cannot be seen.
            if (blur < 0.012f) blur = 0;
            if (fabsf(sc - 1) < 0.004f) sc = 1;
            const WPos &p = L.w[k];
            const float y = roundf(p.y + (1 - e) * 18 - qe * 36);
            // Held words are set bigger (bloom_layout). A glow behind them was the slow upscaled path
            // over the biggest words on screen: Bloom's frames ran 40% longer for it.
            S.mask(0x20000 + i * 64 + (uint32_t)k, p.m, ax_of(p.m), ay_of(p.m), p.x, y, sc, p.rot, ink, opa, blur);
        }
    }
    // The next line's words and both their blurred copies (each word comes in through both).
    if (const int nx = next_line(s, a); nx >= 0) ahead_blur(ahead(E.layouts, nx, [&] { return bloom_layout(s, nx, W, H); }), 2);
}

// ---- Paper: one huge condensed word at a time on riso paper
// Paper's cards: words that come quickly after each other share a card (one background, one
// shape, the words stamped on one by one), so the whole screen changes once a card, not once a
// word. A held word gets a card to itself. Lead words only (the background singers' words are a
// caption under the cards, paper_caption); returns each card's word indices.
std::vector<std::vector<int>> paper_cards(const LyLine &l) {
    std::vector<std::vector<int>> out;
    int letters = 0;
    for (int k : lead_idx(l)) {
        const int len = (int)l.words[k].text.size();
        const bool held = emph(l, k) >= 0.55f;
        bool join = !out.empty() && !held;
        if (join) {
            const auto &c = out.back();
            const bool prev_held = emph(l, c.back()) >= 0.55f;
            join = !prev_held && c.size() < 4 && letters + len <= 20 && l.words[k].ms - l.words[c.back()].ms < 430;
        }
        if (join) out.back().push_back(k), letters += len + 1;
        else out.push_back({k}), letters = len;
    }
    return out;
}

const Layout *paper_card(Engine &E, int line, int card, const LyLine &l, const std::vector<int> &c, int W, int H, bool create = true) {
    const int key = line * 64 + card;
    auto it = find_layout(E.cards, key);
    if (it != E.cards.end()) return &it->second;
    if (!create) return nullptr;
    std::vector<std::string> ws;
    std::vector<char> join;   // a CJK run's units: no space between
    for (size_t j = 0; j < c.size(); j++) ws.push_back(upper(strip_punct(l.words[c[j]].text))), join.push_back(j > 0 && l.words[c[j]].join);
    const int n = (int)ws.size();
    int pmax = n == 1 ? 432 : n == 2 ? 336 : 264;
    if (l.bgs == 2) pmax = pmax * 62 / 100 / 8 * 8;   // a line all in brackets: smaller
    // A line with background singers keeps the bottom clear for their caption.
    const float cy = H / 2.f - (l.bgs == 1 ? 50 : 0);
    const int mh = H - 90 - (l.bgs == 1 ? 140 : 0);
    Layout L = layout_centered(ws, ANTON, pmax, 96, W - 170, n == 1 ? 1 : 3, 0.94f, cy, W, mh, nullptr, &join);
    // A mask there was no memory for would leave the card blank: smaller type instead.
    bool failed = false;
    for (auto &w : L.w) failed |= w.m->failed;
    if (failed) L = layout_centered(ws, ANTON, std::max(96, L.px * 6 / 10 / 8 * 8), 72, W - 170, 3, 0.94f, cy, W, mh, nullptr, &join);
    return &E.cards.emplace(key, std::move(L)).first->second;
}

// The background singers' words (in brackets) on a line that has a lead too: a small caption
// along the bottom, stamped on as they are sung. Kept with the cards, under the line's own key.
Layout paper_caption_layout(const LyLine &l, int W, int H) {
    std::vector<int> idx;
    std::vector<std::string> ws;
    std::vector<char> join;
    for (int k = 0; k < (int)l.words.size(); k++)
        if (apart(l, k)) join.push_back(!ws.empty() && l.words[k].join), idx.push_back(k), ws.push_back(upper(strip_punct(l.words[k].text)));
    return scatter(layout_centered(ws, ANTON, 64, 40, W - 200, 2, 1.0f, H - 66, W, 130, nullptr, &join), idx, l.words.size());
}
int paper_caption_key(int line) { return -1 - line; }

static const uint32_t riso[] = {0xE4553A, 0x1E5F6E, 0xF1E8D6, 0x3F8FC0, 0xF1B238, 0xE97FA8};
static const uint32_t riso_ink[] = {0x18343B, 0xF1E8D6, 0xD84A33, 0xF6EFE0, 0x2A2A6E, 0x1E3F7A};
int paper_ci(uint32_t n) { return n == 0xFFFFFF ? 2 : (int)((n * 2654435761u) >> 8) % 6; }   // card n's paper colour
lv_color_t paper_ink(int ci) { return readable(lv_color_hex(riso_ink[ci]), lv_color_hex(riso[ci])); }
// A second ink for the background singers' caption: another riso colour that reads on the paper and
// on the shape behind (shc, when there is one), and is not the lead's ink.
lv_color_t paper_ink2(int ci, lv_color_t inkc, const lv_color_t *shc) {
    const lv_color_t paper = lv_color_hex(riso[ci]);
    for (int t = 1; t < 12; t++) {
        const int j = (ci + t) % 6;
        const lv_color_t c = lv_color_hex(t < 6 ? riso[j] : riso_ink[j]);
        if (contrast(c, paper) >= DIM && (!shc || contrast(c, *shc) >= DIM) && contrast(c, inkc) >= 1.6f) return c;
    }
    return shc ? readable(mix(inkc, paper, 0.7f), {paper, *shc}, DIM) : readable(mix(inkc, paper, 0.7f), paper, DIM);
}

// Card n's shape (null for none, or, with make false, while it is not made) and its colour.
Mask *paper_shape(uint32_t n, const Layout &L, int ci, lv_color_t inkc, bool make, lv_color_t &col) {
    const int sh = (int)(hash01(n, 7) * 6);
    if (sh >= 5) return nullptr;
    static const Shape shapes[] = {SPLAT, BURST, DOTS, RING, CLOVER};
    const Shape kind = shapes[sh];
    static const uint8_t shape_col[6][3] = {{2, 4, 5}, {3, 4, 5}, {1, 3, 5}, {2, 4, 5}, {0, 1, 5}, {1, 2, 4}};
    int cj = -1;
    for (int t = 0, t0 = (int)(hash01(n, 9) * 3) % 3; t < 3 && cj < 0; t++) {
        const int c2 = shape_col[ci][(t0 + t) % 3];
        if (contrast(lv_color_hex(riso[c2]), inkc) >= 3.f && contrast(lv_color_hex(riso[c2]), lv_color_hex(riso[ci])) >= DECOR) cj = c2;
    }
    if (cj < 0) return nullptr;
    col = lv_color_hex(riso[cj]);
    const float span = L.w.empty() ? 400.f : std::max(L.bottom - L.top, 300.f);
    const float sc = std::clamp(roundf(span / 620.f * 10) / 10, 0.5f, 1.1f);
    return shape_mask(kind, (int)(hash01(n, 5) * 4), sc, kind == SPLAT ? (int)(hash01(n, 2) * 4) * 90.f : 0.f, make);
}

// Before the first line: Paper's shapes on their own, flipped like its cards (a new one every 2 s,
// stamped down on its first beat) and jittering on twos, on the blank paper.
void paper_idle(Scene &S, int32_t t, int W, int H) {
    static const Shape kinds[] = {SPLAT, RING, BURST};   // centre pieces: the scattered ones are whole-screen redraws
    static const uint8_t cols[] = {1, 3, 5};             // riso colours that stand off the cream paper (riso[2])
    const int beat = (int)(t / 125), card = beat / 16;
    const uint32_t n = 0xE00000 + (uint32_t)card;
    Mask *m = shape_mask(kinds[card % 3], (int)(hash01(n, 5) * 4), 0.7f);
    auto jit = [&](int salt) { return roundf((hash01((uint32_t)(beat / 2) * 31 + salt, n) - 0.5f) * 10); };
    const float stamp = beat % 16 == 0 ? 1.f : 0.f;
    S.mask(0x30001, m, m->img.w / 2.f, m->img.h / 2.f, W / 2 + jit(3) + stamp * 18, H / 2 + jit(4) - stamp * 10, 1, 0, lv_color_hex(riso[cols[(card + card / 3) % 3]]), 1);
}

void style_paper(Engine &E, Scene &S, int W, int H) {
    const Song &s = E.song;
    int a = active_line(s, E.t, 40), k = -1;
    const int a0 = a;   // the line being sung: its background singers' caption, even while a card holds
    if (a >= 0) {
        const LyLine &l = s.lines[a];
        for (int i : lead_idx(l)) if (l.words[i].ms <= E.t + 40) k = i;
        // A line whose first lead word comes after the line's start: the last card holds till then.
        if (k < 0 && a > 0) a--, k = last_lead(s.lines[a]);
    }
    std::vector<std::vector<int>> cards;
    int ck = -1;
    if (k >= 0) {
        cards = paper_cards(s.lines[a]);
        for (int c = 0; c < (int)cards.size(); c++) if (cards[c][0] <= k) ck = c;
    }
    const uint32_t n = ck < 0 ? 0xFFFFFF : (uint32_t)a * 64 + (uint32_t)ck;
    const int ci = paper_ci(n);
    S.bg.top = S.bg.bottom = lv_color_hex(riso[ci]);
    const lv_color_t inkc = paper_ink(ci);
    S.bg.grain = 52, S.bg.grain_col = lv_color_hex(0x1A1410);
    // Stop motion, like a riso flip book: everything moves 8 times a second by whole pixels and is
    // never scaled or turned while shown, so each frame is plain copies. A word lands a little off
    // and knocked sideways on its first beat (a stamp), then jitters with the card.
    const int beat = (int)(E.t / 125);
    auto jit_at = [&](int b, int salt, float amp) { return roundf((hash01((uint32_t)b * 31 + salt, n) - 0.5f) * 2 * amp); };
    auto jit = [&](int salt, float amp) { return jit_at(beat, salt, amp); };
    // The background singers' caption, in a second ink, on twos like the shapes (made ahead, with
    // the line before; made here only if that never had a quiet tick).
    auto caption = [&](const lv_color_t *shc) {
        if (a0 < 0 || s.lines[a0].bgs != 1) return;
        const LyLine &cl = s.lines[a0];
        auto it = find_layout(E.cards, paper_caption_key(a0));
        if (it == E.cards.end()) it = E.cards.emplace(paper_caption_key(a0), paper_caption_layout(cl, W, H)).first;
        const Layout &C = it->second;
        const lv_color_t ink2 = paper_ink2(ci, inkc, shc);
        for (int i = 0; i < (int)cl.words.size(); i++) {
            if (!apart(cl, i)) continue;
            const int32_t d = E.t - cl.words[i].ms + 40;
            if (d < 0) continue;
            const WPos &p = C.w[i];
            const float stamp = d < 125 ? 1.f : 0.f;
            S.mask(0x38000 + (uint32_t)i, p.m, roundf(ax_of(p.m)), roundf(p.m->base - C.px * 0.37f), roundf(p.x) + jit_at(beat / 2, 30 + i, 3) + stamp * 10,
                   roundf(p.y + C.px * 0.01f) + jit_at(beat / 2, 40 + i, 3) - stamp * 6, 1, 0, ink2, 1);
        }
    };
    // The next line's caption, made ahead (after its first card: one make a tick).
    auto caption_ahead = [&](int line) {
        if (line >= 0 && line < (int)s.lines.size() && s.lines[line].bgs == 1)
            ahead(E.cards, paper_caption_key(line), [&] { return paper_caption_layout(s.lines[line], W, H); });
    };
    if (n == 0xFFFFFF) {   // before the first word
        paper_idle(S, E.t, W, H);
        caption(nullptr);
        // The first card's words made ahead, one a tick (as each next card is below).
        if (!s.lines.empty() && !s.lines[0].words.empty() && !g_made && !g_baked) try {
                Ahead on;
                paper_card(E, 0, 0, s.lines[0], paper_cards(s.lines[0])[0], W, H, true);
            } catch (const NotYet &) {}
        if (!s.lines.empty() && find_layout(E.cards, 0) != E.cards.end()) caption_ahead(0);
        return;
    }
    const LyLine &l = s.lines[a];
    const Layout &L = *paper_card(E, a, ck, l, cards[ck], W, H);
    // A shape behind most cards, in another riso colour: four variants and four turns, so a song
    // reuses a handful of shapes instead of making one per card.
    lv_color_t shc;
    Mask *sm = paper_shape(n, L, ci, inkc, true, shc);
    if (sm)
        // The shape is on twos (4 moves a second) under words on ones: animators' layering, and each
        // beat in between redraws only the words, not the shape's whole square.
        S.mask(0x30001, sm, sm->img.w / 2, sm->img.h / 2, W / 2 + jit_at(beat / 2, 3, 5), H / 2 + jit_at(beat / 2, 4, 5), 1, 0, shc, 1);
    // A line all in brackets: quieter ink.
    const lv_color_t paper = lv_color_hex(riso[ci]);
    const lv_color_t ink = l.bgs != 2 ? inkc : sm ? readable(mix(inkc, paper, 0.6f), {paper, shc}, DIM) : readable(mix(inkc, paper, 0.6f), paper, DIM);
    const std::vector<int> &cw = cards[ck];
    for (size_t j = 0; j < cw.size() && cw[j] <= k; j++) {
        const int i = cw[j];
        const WPos &p = L.w[j];
        const int32_t d = E.t - l.words[i].ms + 40;
        const float stamp = d < 125 ? 1.f : 0.f;
        S.mask(0x30010 + (uint32_t)i, p.m, roundf(ax_of(p.m)), roundf(p.m->base - L.px * 0.37f), roundf(p.x) + jit(10 + i, 4) + stamp * 18,
               roundf(p.y + L.px * 0.01f) + jit(20 + i, 4) - stamp * 10, 1, 0, ink, 1);
    }
    caption(sm ? &shc : nullptr);
    // The next card's words, made now while this one holds (at most one card a tick, none while
    // other masks were made): its first frame is then plain copies, not a stall. Only this card and
    // the next are kept: a card gone by gives its memory back.
    // Its shape too, on a later tick than its words: one big make a tick.
    const Layout *next = nullptr;
    uint32_t nn = 0;
    // Built ahead (see NotYet): one word a tick.
    auto card_ahead = [&](int line, int card, const LyLine &ll, const std::vector<int> &c) -> const Layout * {
        if (g_made || g_baked) return paper_card(E, line, card, ll, c, W, H, false);
        try {
            Ahead on;
            return paper_card(E, line, card, ll, c, W, H, true);
        } catch (const NotYet &) { return nullptr; }
    };
    if (ck + 1 < (int)cards.size()) next = card_ahead(a, ck + 1, l, cards[ck + 1]), nn = (uint32_t)a * 64 + (uint32_t)(ck + 1);
    else if (a + 1 < (int)s.lines.size() && !s.lines[a + 1].words.empty()) {
        auto nc = paper_cards(s.lines[a + 1]);
        next = card_ahead(a + 1, 0, s.lines[a + 1], nc[0]), nn = (uint32_t)(a + 1) * 64;
        if (next) caption_ahead(a + 1);
    }
    if (next) {
        const int nci = paper_ci(nn);
        lv_color_t c;
        paper_shape(nn, *next, nci, paper_ink(nci), g_made == 0, c);
    }
}

// ---- Brutal: giant lowercase slamming in, cropped, a block on the word being sung, a camera.
// Most lines fit the screen; the camera punches in on the line's longest-held word. Some ("track")
// are one row of bigger type the camera follows word to word, and some of those turn a corner a
// quarter round halfway and run on down (or up) the page, the camera turning with them.
bool brutal_is_track(const Song &s, int a) {
    const size_t n = lead_idx(s.lines[a]).size();
    return n >= 3 && n <= 9 && hash01(a, 7) < 0.45f;
}
Layout brutal_layout(const Song &s, int a, int W, int H) {
    const LyLine &l = s.lines[a];
    Layout L;
    // The lead's words (positions below are theirs, in order; scattered to the line's at the end).
    const std::vector<int> idx = lead_idx(l);
    const float sz = l.bgs == 2 ? 0.62f : 1;   // a line all in brackets: smaller
    auto jn = [&](size_t i) { return l.words[idx[i]].join; };
    std::vector<std::string> ws;
    for (int k : idx) ws.push_back(lower(strip_punct(l.words[k].text)));
    std::vector<int> w100(ws.size());
    int total = 0;
    for (size_t i = 0; i < ws.size(); i++) total += (w100[i] = text_width(ARCHIVO, 100, ws[i]));
    const int sp100 = text_width(ARCHIVO, 100, " ") / 2;   // tight
    // Rows start at a ragged margin (0..40 px in from 48) and stay on screen.
    const int margin = 48, maxw = W - 2 * margin - 40;
    int longest = 1;
    for (int v : w100) longest = std::max(longest, v);
    // The line's ink, from its tallest letter to its deepest descender, relative to a word's
    // anchor, per 100 px: the block covers all of it, and rows sit far enough apart that a
    // block clears the rows above and below.
    float asc = 0, desc = 0;
    for (size_t i = 0; i < ws.size(); i++) {
        const Mask *m = text_mask(ARCHIVO, 100, ws[i]);
        if (m->ink_bot <= m->ink_top) continue;
        asc = std::min(asc, m->ink_top - ay_of(m)), desc = std::max(desc, m->ink_bot - ay_of(m));
    }
    // The camera's word: the most held, if it is held long enough to be worth a move.
    for (int i = 0; i < (int)ws.size(); i++) {
        const float e = emph(l, idx[i]);
        if (e >= 0.3f && e > L.focus_e) L.focus = idx[i], L.focus_e = e;
    }
    // Background words (in brackets): a caption along the bottom, on a bar of the block's
    // colour, in the screen and not the world, so no camera move crops it (style_brutal).
    auto caption = [&](Layout &F) {
        if (l.bgs != 1) return;
        int cpx = 56, wsum = 0;
        const int csp = text_width(ARCHIVO, 100, " ") * cpx / 200;
        for (int k = 0; k < (int)l.words.size(); k++) if (apart(l, k)) wsum += text_width(ARCHIVO, cpx, lower(strip_punct(l.words[k].text))) + csp;
        if (wsum > W - 2 * margin - 28) cpx = std::max(32, cpx * (W - 2 * margin - 28) / wsum / 2 * 2);
        float x = margin + 14;
        bool first = true;
        for (int k = 0; k < (int)l.words.size(); k++) {
            if (!apart(l, k)) continue;
            Mask *m = text_mask(ARCHIVO, cpx, lower(strip_punct(l.words[k].text)));
            if (!first && !l.words[k].join) x += text_width(ARCHIVO, 100, " ") * cpx / 200;
            F.w[k] = {m, x + m->adv / 2.f, H - 22 - cpx * 0.62f};
            x += m->adv, first = false;
        }
    };
    if (brutal_is_track(s, a)) {
        L.mode = 1;
        // Held words set bigger (the camera stays at 1:1 and pans plain copies), and still whole.
        std::vector<float> g(ws.size());
        int px = (int)(250 * sz);
        for (size_t i = 0; i < ws.size(); i++) g[i] = 1 + 0.25f * emph(l, idx[i]), px = std::min(px, (int)((W - 220) * 100 / (w100[i] * g[i])));
        px = std::max(px, 120);
        const int sp = sp100 * px / 100 * 2;
        L.px = px;
        const float A = asc * px / 100, D = desc * px / 100;
        L.top = A - 6 * px / 100.f, L.bottom = D + 6 * px / 100.f;
        const int n = (int)ws.size();
        const int turn = n >= 4 && hash01(a, 8) < 0.7f ? (n + 1) / 2 : n;
        const float dir = hash01(a, 9) < 0.5f ? 90 : -90;   // down, or up
        float x = 0, y = 0;
        for (int i = 0; i < n; i++) {
            Mask *m = text_mask(ARCHIVO, g[i] > 1 ? (int)(px * g[i]) / 4 * 4 : px, ws[i]);
            if (i < turn) {
                if (i && jn(i)) x -= sp;   // a CJK run's unit: no space before
                L.w.push_back({m, x + m->adv / 2.f, 0});
                x += m->adv + sp;
                continue;
            }
            // Round the corner: a column right of the row's end, its words turned a quarter, tops
            // outward going down (from the row's top), inward going up (from its bottom).
            if (i == turn) {
                const float edge = x;   // the row's end plus a space
                x = dir > 0 ? edge + L.bottom : edge - L.top;
                y = dir > 0 ? L.top : L.bottom;
            } else if (jn(i)) y -= dir > 0 ? sp : -sp;
            const float c = dir > 0 ? y + m->adv / 2.f : y - m->adv / 2.f;
            L.w.push_back({m, x, c, 1, dir, 0});
            y += dir > 0 ? m->adv + sp : -(m->adv + sp);
        }
        L = scatter(L, idx, l.words.size());
        caption(L);
        return L;
    }
    const float span100 = desc - asc + 12, pitch100 = span100 + 5;   // 6 px padding round the ink, 5 px between rows
    const int px_top = (int)(330 * sz) / 10 * 10;
    int px = px_top;
    for (; px > 90; px -= 10) {
        if (longest * px / 100 > maxw) continue;
        int rows = 1, x = 0;
        for (size_t i = 0; i < ws.size(); i++) {
            int ww = w100[i] * px / 100, sp = jn(i) ? 0 : sp100 * px / 100;
            if (x && x + sp + ww > maxw) rows++, x = ww;
            else x += (x ? sp : 0) + ww;
        }
        // (and clear of the caption's bar, when there is one)
        if (((rows - 1) * pitch100 + span100) * px / 100 <= H - 60 - (l.bgs == 1 ? 120 : 0)) break;
    }
    px = std::min(px, std::max(40, maxw * 100 / longest));
    L.px = px;
    const int sp = sp100 * px / 100;
    L.top = (asc - 6) * px / 100, L.bottom = (desc + 6) * px / 100;
    const float pitch = pitch100 * px / 100;
    float x = margin + hash01(a, 1) * 40, y = 0;
    std::vector<int> row_of;
    int row = 0;
    for (size_t i = 0; i < ws.size(); i++) {
        Mask *m = text_mask(ARCHIVO, px, ws[i]);
        if (i && jn(i)) x -= sp;   // a CJK run's unit: no space before
        if (x > margin + 40 && x + m->adv > margin + 40 + maxw) row++, x = margin + hash01(a, 2 + row) * 40;
        L.w.push_back({m, x + m->adv / 2.f, row * pitch});
        row_of.push_back(row);
        x += m->adv + sp;
    }
    const float block = row * pitch;
    const float y0 = (H - block - L.top - L.bottom) / 2.f - (l.bgs == 1 ? 44 : 0);
    for (auto &w : L.w) w.y += y0;
    L = scatter(L, idx, l.words.size());
    caption(L);
    return L;
}

// Where the camera looks for word k of a line: fit lines rest square on the screen and close in on
// their held word; track lines keep the word being sung in the middle, upright.
Cam brutal_aim(const Layout &L, int cur, int W, int H) {
    Cam c{W / 2.f, H / 2.f, 1, 0};
    const float mid = (L.top + L.bottom) / 2;   // the middle of the line's ink, from a word's anchor
    if (L.mode == 1) {
        const int k = std::max(cur, 0);
        const WPos &w = L.w[k];
        const float r = w.rot * 3.14159265f / 180, m = mid * w.m->px / L.px;   // a held word is set bigger: its band too
        c = {w.x - sinf(r) * m, w.y + cosf(r) * m, 1, -w.rot};
        return c;
    }
    if (L.focus >= 0 && cur == L.focus) {
        const WPos &w = L.w[cur];
        const float z = std::min({1 + 0.5f * L.focus_e, (W - 140.f) / (w.m->adv + L.px * 0.12f), (H - 60.f) / (L.bottom - L.top)});
        if (z >= 1.06f) c = {w.x, w.y + mid, z, 0};
    }
    return c;
}

void style_brutal(Engine &E, Scene &S, int W, int H) {
    const Song &s = E.song;
    Hsv c = to_hsv(E.cover);
    const lv_color_t vivid = c.s < 0.12f ? lv_color_hex(0x2B3BE6) : hsv(c.h, std::max(0.8f, c.s), 0.88f);
    struct P { lv_color_t bg, fg, block, onblock; };
    const P pals[] = {{vivid, white(), black(), lv_color_hex(0xFFD60A)},
                      {white(), vivid, black(), white()},
                      {black(), white(), vivid, white()},
                      {lv_color_hex(0xFFD60A), black(), vivid, white()}};
    const int a = active_line(s, E.t, 30);
    P p = pals[a < 0 ? 0 : (int)(((uint32_t)a * 2654435761u) >> 12) % 4];
    // A yellow cover makes "vivid" yellow: the type, the block and the type on it each keep apart.
    p.fg = readable(p.fg, p.bg);
    // The block also lands on the edges of the rows above and below: the type must read on it too.
    // First candidate that stands off the background and carries the type; else the best of them.
    {
        const lv_color_t cands[] = {p.block, mix(black(), p.block, 0.45f), mix(white(), p.block, 0.45f), black(), white()};
        lv_color_t best = p.block;
        float best_s = -1;
        for (lv_color_t b : cands) {
            const float sc = std::min(contrast(b, p.fg) / 3.f, contrast(b, p.bg) / DECOR);
            if (sc >= 1) { best = b; break; }
            if (sc > best_s) best_s = sc, best = b;
        }
        p.block = best;
    }
    p.onblock = readable(p.onblock, p.block);
    S.bg.top = S.bg.bottom = p.bg;
    S.no_bake = true;   // turned only by the camera, a new angle every frame while it turns
    const int nx = next_line(s, a);
    auto next = [&] { if (nx >= 0) ahead(E.layouts, nx, [&] { return brutal_layout(s, nx, W, H); }); };
    if (a < 0) {   // before the first line: the block, a cursor blinking at the margin
        E.cam_line = -1;
        const int ch = H * 3 / 10;
        idle_cursor(S, 0x40000, E.t, 64 + ch * 11 / 40, H / 2, ch * 11 / 20, ch, p.block, intro_left(s, E.t, 30));
        next();
        return;
    }
    const LyLine &l = s.lines[a];
    auto it = find_layout(E.layouts, a);
    if (it == E.layouts.end()) it = E.layouts.emplace(a, brutal_layout(s, a, W, H)).first;
    const Layout &L = it->second;
    // The lead word being sung (the background singers' caption is not the camera's).
    int cur = -1, first = -1;
    for (int k = 0; k < (int)l.words.size(); k++) {
        if (apart(l, k)) continue;
        if (first < 0) first = k;
        if (l.words[k].ms <= E.t + 30) cur = k;
    }
    // A new line is a cut; within it the camera moves.
    const Cam want = brutal_aim(L, cur >= 0 ? cur : first, W, H);
    if (E.cam_line != a) E.cam.cut(want), E.cam_line = a;
    else E.cam.aim(want);
    E.cam.step(E.dt);
    const View V(E.cam.get(), W, H);
    // The block follows the word being sung, fast, in the world (turned words' boxes turn too).
    if (cur >= 0) {
        const WPos &w = L.w[cur];
        const float g = (float)w.m->px / L.px, mid = (L.top + L.bottom) / 2 * g, r = w.rot * 3.14159265f / 180;
        float tw = w.m->adv + L.px * 0.12f * g, th = (L.bottom - L.top) * g, tx = w.x - sinf(r) * mid, ty = w.y + cosf(r) * mid;
        if (L.mode == 0) tw = std::min(tw, (float)W - 16), tx = std::clamp(tx, 8 + tw / 2, W - 8 - tw / 2);
        if (w.rot != 0) std::swap(tw, th);
        if (E.block_line != a) E.bx = tx, E.by = ty, E.bw = tw, E.bh = th, E.block_line = a;
        const float k = 1 - expf(-E.dt * 28);
        E.bx += (tx - E.bx) * k, E.by += (ty - E.by) * k, E.bw += (tw - E.bw) * k, E.bh += (th - E.bh) * k;
        if (V.square) {   // mid-turn it would be a turned rectangle: it waits for the camera
            float X1, Y1, X2, Y2;
            V.map(E.bx - E.bw / 2, E.by - E.bh / 2, X1, Y1), V.map(E.bx + E.bw / 2, E.by + E.bh / 2, X2, Y2);
            S.rect(0x40000, (int)std::min(X1, X2), (int)std::min(Y1, Y2), (int)std::max(X1, X2), (int)std::max(Y1, Y2), p.block, 1);
        }
    }
    // A line all in brackets: quieter type.
    const lv_color_t fg = l.bgs == 2 ? readable(mix(p.fg, p.bg, 0.6f), p.bg, DIM) : p.fg;
    // The background singers' caption: a bar of the block's colour along the bottom, in the screen,
    // growing under each word as it is sung (it rises in).
    float bx2 = -1, by1 = 1e9f, by2 = -1e9f;
    int bk = -1;
    for (int k = 0; k < (int)l.words.size(); k++) {
        if (!apart(l, k)) continue;
        const WPos &w = L.w[k];
        if (bk < 0) bk = k;
        by1 = std::min(by1, w.y - ay_of(w.m) + w.m->ink_top), by2 = std::max(by2, w.y - ay_of(w.m) + w.m->ink_bot);
        const float d = (float)(E.t - l.words[k].ms + 30);
        if (d >= 0) bx2 = std::max(bx2, w.x - w.m->adv / 2.f + w.m->adv * ease_out_expo(d / 160.f));
    }
    if (bk >= 0 && bx2 > 0) {
        const float bx1 = L.w[bk].x - L.w[bk].m->adv / 2.f;
        S.rect(0x40001, (int)bx1 - 14, (int)by1 - 10, (int)bx2 + 14, (int)by2 + 10, p.block, 1);
        for (int k = 0; k < (int)l.words.size(); k++) {
            if (!apart(l, k)) continue;
            const float d = (float)(E.t - l.words[k].ms + 30);
            if (d < 0) continue;
            const WPos &w = L.w[k];
            const float e = ease_out_expo(d / 200.f);
            S.mask(0x40100 + (uint32_t)k, w.m, ax_of(w.m), ay_of(w.m), w.x, roundf(w.y + (1 - e) * 24), 1, 0, p.onblock, clamp01(d / 120.f));
        }
    }
    for (int k = 0; k < (int)l.words.size(); k++) {
        const float d = (float)(E.t - l.words[k].ms + 30);
        if (d < 0 || apart(l, k)) continue;
        const WPos &w = L.w[k];
        const float e = ease_out_expo(d / 200.f);
        float x = w.x, y = w.y;
        if (L.mode == 0) {
            const float dir = (k & 1) ? -1.f : 1.f;
            x = std::clamp(w.x + dir * (1 - e) * 160, w.m->adv / 2.f + 8, W - 8 - w.m->adv / 2.f);   // slides in, never off screen
        } else {   // pushed in from further along its row
            const float r = w.rot * 3.14159265f / 180, push = (1 - e) * 120;
            x += cosf(r) * push, y += sinf(r) * push;
        }
        float X, Y;
        V.map(x, y, X, Y);
        S.mask(0x40100 + (uint32_t)k, w.m, ax_of(w.m), ay_of(w.m), X, Y, V.z, w.rot + V.th, k == cur ? p.onblock : fg, 1);
    }
    next();
}

// ---- Soft: pastel sky, rounded type rising, a brush swash under the last word
Layout soft_layout(const Song &s, int i, int W, int H) {
    const LyLine &l = s.lines[i];
    const std::vector<int> idx = lead_idx(l);
    std::vector<std::string> ws;
    std::vector<float> grow;
    std::vector<char> join;
    for (int k : idx) ws.push_back(l.words[k].text), grow.push_back(1 + 0.14f * emph(l, k)), join.push_back(l.words[k].join);   // held words, bigger
    const int pmax = l.bgs == 2 ? 72 : 104;   // a line all in brackets: smaller
    Layout L = scatter(layout_centered(ws, FREDOKA, pmax, 48, W - 220, 2, 1.12f, H / 2.f - 20, W, H - 140 - (l.bgs == 1 ? 90 : 0), &grow, &join), idx, l.words.size());
    if (l.bgs == 1) place_bg(L, l, FREDOKA, std::max(44, L.px * 62 / 100 / 2 * 2), W, W - 260, H / 2.f - 20, 60, H - 50, false, [](const std::string &t) { return t; });
    return L;
}

Mask *soft_moon(int i, bool make = true) { return shape_mask(DISC, 0, 0.55f + 0.15f * hash01(i, 5), 0, make); }
Mask *soft_swash(int i, const Layout &L, const LyLine &l, bool make = true) {
    return shape_mask(SWASH, i, std::clamp((L.w[last_lead(l)].m->adv * 1.25f) / 900, 0.25f, 1.2f), 0, make);
}

void style_soft(Engine &E, Scene &S, int W, int H) {
    const Song &s = E.song;
    Hsv c = to_hsv(E.cover);
    const float h = c.s < 0.12f ? 205 : c.h;
    S.bg.top = hsv(h, 0.10f, 0.99f), S.bg.bottom = hsv(h, 0.32f, 0.93f), S.bg.grad = true;
    // On both ends of the sky, and on the moon (white at 55%) the words can cross.
    const lv_color_t ink = readable(hsv(h, 0.62f, 0.42f), {S.bg.top, S.bg.bottom, mix(white(), S.bg.bottom, 0.55f)});
    const int a = active_line(s, E.t, 120);
    // Before the first line: a pale moon bobbing slowly on the sky (by whole pixels, ~5 a second:
    // each one redraws its square).
    if (a < 0) {
        Mask *moon = shape_mask(DISC, 0, 0.7f);
        S.mask(0x50000 - 1, moon, moon->img.w / 2, moon->img.h / 2, W / 2.f, roundf(H * 0.36f + 8 * sinf(E.t * (6.2831853f / 6000))), 1, 0, white(),
               0.55f * intro_left(s, E.t, 120));
    }
    // A pale moon, placed per line, fading between lines.
    for (int i = std::max(0, a - 1); i <= a; i++) {
        const LyLine &l = s.lines[i];
        if (l.words.empty()) continue;
        const int32_t ex = line_exit(s, i);
        const float q = clamp01((E.t - ex) / 360.f);
        if (q >= 1) continue;
        auto it = find_layout(E.layouts, i);
        if (it == E.layouts.end()) it = E.layouts.emplace(i, soft_layout(s, i, W, H)).first;
        const Layout &L = it->second;
        const float qe = ease_in_cubic(q);
        const float in0 = clamp01((E.t - l.words[0].ms + 120) / 700.f);
        Mask *moon = soft_moon(i);
        const float mx = W * (0.18f + 0.64f * hash01(i, 3)), my = H * (0.2f + 0.15f * hash01(i, 4));
        S.mask(0x50000 + i, moon, moon->img.w / 2, moon->img.h / 2, roundf(mx), roundf(my - qe * 40), 1, 0, white(),
               0.55f * ease_out_cubic(in0) * (1 - q));
        for (size_t k = 0; k < l.words.size(); k++) {
            const float d = (float)(E.t - l.words[k].ms + 40);
            if (d < 0) continue;
            const float e = ease_out_cubic(d / 640.f);
            const WPos &p = L.w[k];
            // The blur clears in ~300 ms (its square), while the rise runs on: a word in focus is a
            // plain copy, a blurred one two layers, one of them scaled.
            float y = p.y + (1 - e) * 42 - qe * 90, opa = clamp01(d / 260.f) * (1 - qe) * (l.words[k].bg ? 0.6f : 1), blur = std::max((1 - e) * (1 - e) * 0.5f, std::min(qe * 0.8f, 0.5f));   // in and out through the light blur only
            if (blur < 0.015f) blur = 0;
            S.mask(0x50100 + i * 64 + (uint32_t)k, p.m, ax_of(p.m), ay_of(p.m), p.x, y, 1, 0, ink, opa, blur);
        }
        // The swash under the last word, drawn on once it is sung.
        const size_t last = (size_t)last_lead(l);
        const float ds = (float)(E.t - l.words[last].ms - 80);
        if (ds > 0) {
            const WPos &p = L.w[last];
            Mask *sw = soft_swash(i, L, l);
            const float rv = ease_in_out(ds / 460.f);
            S.mask(0x50080 + i, sw, sw->img.w / 2, sw->img.h / 2, roundf(p.x + sw->img.w * 0.03f), roundf(p.y + L.px * 0.62f - qe * 90), 1, 0, ink,
                   0.85f * (1 - q), std::min(qe * 0.6f, 0.5f), rv);
        }
    }
    // The next line's words, their light blur (they rise out of it), its moon and its swash.
    if (const int nx = next_line(s, a); nx >= 0)
        if (const Layout *N = ahead(E.layouts, nx, [&] { return soft_layout(s, nx, W, H); })) {
            ahead_blur(N, 1);
            soft_moon(nx, !g_made && !g_baked);   // a lookup keeps it; made only in a tick that made nothing else
            if (!N->w.empty()) soft_swash(nx, *N, s.lines[nx], !g_made && !g_baked);
        }
}

// ---- Marker: hand lettering, each word written on, some hollow
Layout marker_layout(const Song &s, int i, int W, int H) {
    const LyLine &l = s.lines[i];
    Layout L;
    const std::vector<int> idx = lead_idx(l);
    L.w.assign(l.words.size(), WPos{nullptr, 0, 0});
    const int n = (int)idx.size();
    // A CJK run's units share its first unit's size and treatment and move with it, and lean only
    // a little.
    auto run0 = [&](int k) { while (k > 0 && l.words[k].join) k--; return k; };
    const int maxw = W - 160;
    std::vector<std::string> tx(l.words.size());
    for (int k : idx) tx[k] = strip_punct(l.words[k].text);
    float base = (n <= 3 ? 200 : n <= 6 ? 150 : 118) * (l.bgs == 2 ? 0.62f : 1);   // a line all in brackets: smaller
    auto size = [&](int k) {
        const float em = emph(l, k);   // a held word: bigger, highlighted
        const int px = (int)(base * (0.7f + 0.6f * hash01(i * 64 + run0(k), 11)) * (1 + 0.3f * em));
        const int w100 = std::max(1, text_width(MARKER, 100, tx[k]));
        return std::clamp(std::min(px, maxw * 100 / w100), 56, 260) / 4 * 4;
    };
    // Rows of held words could run off the screen (five long held words, a row each): smaller
    // until they fit, measured without making a mask.
    const float room = H - 60 - (l.bgs == 1 ? 110 : 0);
    for (int tries = 0; tries < 8; tries++) {
        float rw = 0, rh = 0, total = 0;
        for (int k : idx) {
            const int px = size(k);
            const float adv = text_width(MARKER, px, tx[k]), sp = l.words[k].join ? 0 : px * 0.22f;
            if (rw > 0 && rw + sp + adv > maxw) total += rh, rw = 0, rh = 0;
            rw += (rw > 0 ? sp : 0) + adv, rh = std::max(rh, px * 0.92f);
        }
        if (total + rh <= room) break;
        base *= 0.86f;
    }
    std::vector<std::vector<int>> rows(1);
    std::vector<float> rw(1, 0), rh(1, 0);
    for (int k : idx) {
        const float em = emph(l, k);
        const int k0 = run0(k);
        const int px = size(k);
        Mask *m = text_mask(MARKER, px, tx[k]);
        WPos p{m, 0, 0};
        p.rot = (hash01(i * 64 + k, 12) - 0.5f) * (l.words[k].join ? 6 : 14);
        float hv = hash01(i * 64 + k0, 13);
        p.treat = em >= 0.5f ? 2 : hv < 0.55f ? 0 : hv < 0.8f ? 1 : 2;   // ink, hollow, highlighted
        const float sp = l.words[k].join ? 0 : px * 0.22f;
        if (rw.back() > 0 && rw.back() + sp + m->adv > maxw) rows.push_back({}), rw.push_back(0), rh.push_back(0);
        p.x = rw.back() + (rw.back() > 0 ? sp : 0) + m->adv / 2.f;
        rw.back() = p.x + m->adv / 2.f;
        rh.back() = std::max(rh.back(), px * 0.92f);
        rows.back().push_back(k);
        L.w[k] = p;
    }
    float total = 0;
    for (float r : rh) total += r;
    float y = (H - total) / 2.f;
    for (size_t r = 0; r < rows.size(); r++) {
        const float off = (W - rw[r]) / 2.f;
        for (int k : rows[r]) {
            const int k0 = std::max(run0(k), rows[r].front());   // a run broken over two rows: each part on its own
            L.w[k].x += off + (hash01(i * 64 + k0, 14) - 0.5f) * 30, L.w[k].y = y + rh[r] / 2 + (hash01(i * 64 + k0, 15) - 0.5f) * 22;
        }
        y += rh[r];
    }
    if (l.bgs == 1) place_bg(L, l, MARKER, std::max(52, (int)base / 2 / 4 * 4), W, W - 200, H / 2.f, 40, H - 40, false, strip_punct);
    return L;
}

// A line's words still to come: outlines and turned copies made ahead, one a tick while nothing
// else is made, so a word is plain copies from its first frame.
void marker_prep(const LyLine &l, const Layout &L, int32_t t) {
    for (size_t k = 0; k < l.words.size() && !g_made && !g_baked; k++) {
        if (t - l.words[k].ms + 60 >= 0) continue;
        const WPos &p = L.w[k];
        if (p.m->failed) continue;
        const int r10 = ((int)lroundf(p.rot * 10) % 3600 + 3600) % 3600;
        if (r10 % 900 == 0) continue;
        if (p.treat != 0 && p.m->outline.a.empty()) { make_outline(*p.m); break; }
        rotated(*p.m, p.m->img, r10);
        if (p.treat != 0 && !g_baked && !p.m->outline.a.empty()) rotated(*p.m, p.m->outline, r10);
    }
}

void style_marker(Engine &E, Scene &S, int W, int H) {
    const Song &s = E.song;
    Hsv c = to_hsv(E.cover);
    const lv_color_t paper = lv_color_hex(0xF7F4EE);
    const lv_color_t ink = readable(c.s < 0.12f ? lv_color_hex(0x5B45D6) : hsv(c.h, std::max(0.65f, c.s), 0.72f), paper);
    S.bg.top = S.bg.bottom = paper;
    S.bg.grain = 22, S.bg.grain_col = lv_color_hex(0x40382C);
    const int a = active_line(s, E.t, 80);
    // Before the first line, a doodle: a marker stroke written on, held and gone, somewhere else
    // each time (four sizes and tilts, so four turned copies at most).
    if (a < 0) {
        const int32_t u = E.t % 3200;
        const int d = (int)(E.t / 3200), v = d & 3;
        Mask *sw = shape_mask(SWASH, 0, 0.65f + 0.1f * v);
        S.mask(0x60000 - 1, sw, sw->img.w / 2, sw->img.h / 2, roundf(W / 2.f + (hash01(d, 2) - 0.5f) * 260), roundf(H / 2.f + (hash01(d, 3) - 0.5f) * 140),
               1, (hash01(v, 4) - 0.5f) * 12, ink, (1 - clamp01((u - 2500) / 400.f)) * intro_left(s, E.t, 80), 0, ease_out_cubic(u / 900.f));
    }
    for (int i = std::max(0, a - 1); i <= a; i++) {
        const LyLine &l = s.lines[i];
        if (l.words.empty()) continue;
        const int32_t ex = line_exit(s, i);
        const float q = clamp01((E.t - ex) / 300.f);
        if (q >= 1) continue;
        auto it = find_layout(E.layouts, i);
        if (it == E.layouts.end()) it = E.layouts.emplace(i, marker_layout(s, i, W, H)).first;
        const Layout &L = it->second;
        for (size_t k = 0; k < l.words.size(); k++) {
            const float d = (float)(E.t - l.words[k].ms + 60);
            if (d < 0) continue;
            const int32_t next = k + 1 < l.words.size() ? l.words[k + 1].ms : l.words[k].ms + 500;
            const float dur = std::clamp((float)(next - l.words[k].ms), 160.f, 420.f + 300 * emph(l, (int)k));   // written as long as it is sung
            const float rv = ease_out_cubic(d / dur);
            const WPos &p = L.w[k];
            const float opa = (1 - q) * (l.words[k].bg ? 0.6f : 1), sc = 1;   // out by fading: a shrink drew every word (and outline) turned; background words quieter
            const uint32_t id = 0x60000 + i * 64 + (uint32_t)k;
            const float ax = ax_of(p.m), ay = ay_of(p.m);
            if (p.treat == 0) S.mask(id, p.m, ax, ay, p.x, p.y, sc, p.rot, ink, opa, 0, rv);
            else {
                S.outline(id, p.m, ax, ay, p.x, p.y, sc, p.rot, ink, opa, rv);
                S.mask(id, p.m, ax, ay, p.x, p.y, sc, p.rot, p.treat == 1 ? paper : mix(ink, paper, 0.22f), opa, 0, rv);
            }
        }
        if (i == a) marker_prep(l, L, E.t);
    }
    // The next line: its words, then their outlines and turned copies.
    if (const int nx = next_line(s, a); nx >= 0)
        if (const Layout *N = ahead(E.layouts, nx, [&] { return marker_layout(s, nx, W, H); })) marker_prep(s.lines[nx], *N, E.t);
}

// ---- Mix: the styles mashed into one. Each word is set in another style's face and comes in the
// way that style brings its words in: Bloom's blur (Figtree), Brutal's slam (Archivo), Soft's rise
// (Fredoka), Marker's write-on, Paper's stamp (Anton). Brutal's block rides on the word being sung,
// over Bloom's gradient; held words grow and glow.
Face mix_face(int i, int k) {
    static const Face fs[] = {FIG, ARCHIVO, FREDOKA, MARKER, ANTON};
    return fs[((int)(hash01(i, 21) * 5) + k * 3) % 5];   // next to each other, never the same face
}
float mix_size(Face f) { return f == ARCHIVO ? 0.8f : f == MARKER ? 1.12f : f == ANTON ? 1.2f : 1.f; }   // to look one size
Layout mix_layout(const Song &s, int i, int W, int H) {
    const LyLine &l = s.lines[i];
    const std::vector<int> idx = lead_idx(l);
    const int n = (int)idx.size();
    // A CJK run's units share its first unit's face (and so its size and its way in).
    auto face = [&](int k) { while (k > 0 && l.words[k].join) k--; return mix_face(i, k); };
    std::vector<std::string> ws(l.words.size());
    std::vector<float> w100(l.words.size());
    for (int k : idx) {
        const Face f = face(k);
        const std::string t = strip_punct(l.words[k].text);
        ws[k] = f == ARCHIVO ? lower(t) : f == ANTON ? upper(t) : t;
        w100[k] = text_width(f, 100, ws[k]) * mix_size(f) * (1 + 0.15f * emph(l, k));   // held words, bigger
    }
    const int maxw = W - 160, rows_max = n <= 3 ? 1 : n <= 6 ? 2 : 3;
    // A line all in brackets: smaller. One with some: room under it for them (place_bg).
    int px = n <= 2 ? 220 : n <= 4 ? 170 : 140;
    if (l.bgs == 2) px = px * 62 / 100 / 4 * 4;
    for (; px > 56; px -= 4) {
        int rows = 1;
        float x = 0;
        bool ok = true;
        for (int k : idx) {
            if (!ok) break;
            const float ww = w100[k] * px / 100, sp = l.words[k].join ? 0 : px * 0.28f;
            if (ww > maxw) ok = false;
            else if (x > 0 && x + sp + ww > maxw) rows++, x = ww;
            else x += (x > 0 ? sp : 0) + ww;
        }
        if (ok && rows <= rows_max && rows * px * 1.32f <= H - 90 - (l.bgs == 1 ? 150 : 0)) break;
    }
    Layout L;
    L.px = px;
    L.w.assign(l.words.size(), WPos{nullptr, 0, 0});
    std::vector<std::vector<int>> rows(1);
    std::vector<float> rw(1, 0);
    std::vector<Mask *> ms(l.words.size());
    for (int k : idx) ms[k] = text_mask(face(k), std::max(24, (int)(px * mix_size(face(k)) * (1 + 0.15f * emph(l, k))) / 2 * 2), ws[k]);
    float wrap = maxw;   // a line with CJK runs: rows of even length
    if (std::any_of(idx.begin(), idx.end(), [&](int k) { return l.words[k].join; })) {
        std::vector<float> a, sps;
        for (int k : idx) a.push_back(ms[k]->adv), sps.push_back(l.words[k].join ? 0 : px * 0.28f);
        wrap = balanced_width(a, sps, maxw);
    }
    for (int k : idx) {
        const Face f = face(k);
        const float sp = l.words[k].join ? 0 : px * 0.28f;
        Mask *m = ms[k];
        if (rw.back() > 0 && rw.back() + sp + m->adv > wrap) rows.push_back({}), rw.push_back(0);
        WPos p{m, rw.back() + (rw.back() > 0 ? sp : 0) + m->adv / 2.f, 0};
        p.treat = (int)f;
        rw.back() = p.x + m->adv / 2.f;
        rows.back().push_back(k);
        L.w[k] = p;
    }
    // Rows share a baseline each (y: the baseline), the block centred on the screen.
    const float pitch = px * 1.32f, y0 = H / 2.f - pitch * (rows.size() - 1) / 2 + px * 0.34f;   // Anton's caps clear the descenders above
    for (size_t r = 0; r < rows.size(); r++)
        for (int k : rows[r]) L.w[k].x += (W - rw[r]) / 2.f, L.w[k].y = y0 + r * pitch;
    L.top = y0 - px * 0.8f, L.bottom = y0 + pitch * (rows.size() - 1) + px * 0.3f;
    // Background words: Bloom's face and way in (blurring in), in a row under the lead.
    if (l.bgs == 1) {
        place_bg(L, l, FIG, std::max(48, px * 45 / 100 / 2 * 2), W, W - 200, H / 2.f, 40, H - 40, true, strip_punct);
        for (int k = 0; k < (int)l.words.size(); k++) if (apart(l, k)) L.w[k].treat = FIG;
    }
    return L;
}

void style_mix(Engine &E, Scene &S, int W, int H) {
    const Song &s = E.song;
    Hsv c = to_hsv(E.cover);
    const lv_color_t bg = c.s < 0.12f ? lv_color_hex(0x6A3DE8) : hsv(c.h, std::max(0.7f, c.s), 0.86f);
    S.bg.top = backdrop(mix(bg, white(), 0.92f), white()), S.bg.bottom = mix(bg, black(), 0.82f), S.bg.grad = true;
    const lv_color_t ink = readable(white(), {S.bg.top, S.bg.bottom});
    // The block: the first of these that stands off both ends of the gradient.
    lv_color_t block = lv_color_hex(0xFFD60A);
    {
        const lv_color_t cands[] = {lv_color_hex(0xFFD60A), lv_color_hex(0x7CFFCB), white(), black()};
        float best = -1;
        for (lv_color_t b : cands) {
            const float sc = std::min(contrast(b, S.bg.top), contrast(b, S.bg.bottom));
            if (sc >= DECOR) { block = b; break; }
            if (sc > best) best = sc, block = b;
        }
    }
    const lv_color_t onblock = readable(black(), block);
    const int a = active_line(s, E.t, 80);
    if (a < 0) {   // before the first line, two styles' waits mashed: Bloom's lights, Brutal's cursor (in Mix's block colour)
        const float f = intro_left(s, E.t, 80);
        idle_bokeh(S, E.t, W, H, ink, f);
        idle_cursor(S, 0x80000, E.t, W / 2, H / 2, 84, 150, block, f);
    }
    for (int i = std::max(0, a - 1); i <= a; i++) {
        const LyLine &l = s.lines[i];
        if (l.words.empty()) continue;
        const float q = clamp01((E.t - line_exit(s, i)) / 380.f);
        if (q >= 1) continue;
        auto it = find_layout(E.layouts, i);
        if (it == E.layouts.end()) it = E.layouts.emplace(i, mix_layout(s, i, W, H)).first;
        const Layout &L = it->second;
        const float qe = ease_in_cubic(q);
        int cur = -1;
        for (int k = 0; k < (int)l.words.size(); k++) if (!apart(l, k) && l.words[k].ms <= E.t + 60) cur = k;   // the lead's
        // The block, on the word being sung (Brutal's, following fast), while the line is on.
        if (i == a && cur >= 0 && q <= 0) {
            const WPos &w = L.w[cur];
            const float pad = L.px * 0.08f;
            const float tx = w.x, ty = w.y + (w.m->ink_top + w.m->ink_bot) / 2.f - w.m->base;
            const float tw = w.m->adv + 2 * pad, th = (w.m->ink_bot - w.m->ink_top) + 2 * pad;
            if (E.block_line != i) E.bx = tx, E.by = ty, E.bw = tw, E.bh = th, E.block_line = i;
            const float k = 1 - expf(-E.dt * 26);
            E.bx += (tx - E.bx) * k, E.by += (ty - E.by) * k, E.bw += (tw - E.bw) * k, E.bh += (th - E.bh) * k;
            S.rect(0x80000, (int)(E.bx - E.bw / 2), (int)(E.by - E.bh / 2), (int)(E.bx + E.bw / 2), (int)(E.by + E.bh / 2), block, 1);
        }
        for (int k = 0; k < (int)l.words.size(); k++) {
            const float d = (float)(E.t - l.words[k].ms + 60);
            if (d < 0) continue;
            const WPos &p = L.w[k];
            float x = p.x, y = p.y, sc = 1, opa = 1, blur = 0, rv = 1;
            switch ((Face)p.treat) {
            case FIG: {   // Bloom: out of a blur, settling from a little bigger
                const float e = ease_out_expo(d / 560.f), es = ease_out_expo(d / 320.f);
                blur = 1 - e, sc = 1.28f - 0.28f * es, opa = clamp01(d / 150.f), y += (1 - e) * 18;
                break;
            }
            case ARCHIVO: x += ((k & 1) ? -1.f : 1.f) * (1 - ease_out_expo(d / 200.f)) * 140; break;   // Brutal: slammed in sideways
            case FREDOKA: {   // Soft: rising out of a light blur
                const float e = ease_out_cubic(d / 640.f);
                y += (1 - e) * 42, opa = clamp01(d / 260.f), blur = (1 - e) * (1 - e) * 0.5f;
                break;
            }
            case MARKER: {   // Marker: written on as long as it is sung
                const int32_t nx = k + 1 < (int)l.words.size() ? l.words[k + 1].ms : l.words[k].ms + 500;
                rv = ease_out_cubic(d / std::clamp((float)(nx - l.words[k].ms), 160.f, 420.f + 300 * emph(l, k)));
                break;
            }
            default: sc = 1.22f - 0.22f * ease_out_expo(d / 220.f), opa = clamp01(d / 70.f); break;   // Paper: stamped down
            }
            if (blur < 0.012f) blur = 0;
            if (fabsf(sc - 1) < 0.004f) sc = 1;
            const float em = emph(l, k), in = clamp01((E.t - l.words[k].ms - word_dur(l, k)) / 300.f);   // the glow: once the word has been sung
            opa *= (1 - q) * (l.words[k].bg ? 0.62f : 1);   // background words quieter
            y = roundf(y - qe * 36);   // out: a fade drifting up by whole pixels
            const bool on_block = i == a && k == cur && q <= 0;
            const lv_color_t col = on_block ? onblock : ink;
            const uint32_t id = 0x80100 + i * 64 + (uint32_t)k;
            if (em > 0.01f && !on_block && q <= 0 && !l.words[k].bg && !p.m->blur[1].a.empty())   // a held word glows once off the block, then holds still (gone as the line leaves)
                S.image(id + 0x4000, p.m->blur[1], ax_of(p.m) / p.m->div[1] + p.m->bpad[1], (float)p.m->base / p.m->div[1] + p.m->bpad[1], x, y,
                        sc * p.m->div[1] * 1.04f, 0, ink, 0.45f * em * in * opa);
            S.mask(id, p.m, ax_of(p.m), p.m->base, x, y, sc, 0, col, opa, blur, rv);
        }
    }
    // The next line's words, then the blurred copies its Bloom and Soft words come in through.
    if (const int nx = next_line(s, a); nx >= 0)
        if (const Layout *N = ahead(E.layouts, nx, [&] { return mix_layout(s, nx, W, H); }))
            for (const WPos &w : N->w) {
                if (g_made || g_baked) break;
                const int levels = w.treat == FIG ? 2 : w.treat == FREDOKA ? 1 : 0;
                bool made = false;
                for (int lv = 0; lv < levels && !made; lv++) if (!w.m->failed && w.m->blur[lv].a.empty()) make_blur(*w.m, lv), made = true;
                if (made) break;
            }
}

void message(Engine &E, Scene &S, int W, int H, const char *text) {
    Hsv c = to_hsv(E.cover);
    const lv_color_t bg = backdrop(c.s < 0.12f ? lv_color_hex(0x3A3A3A) : hsv(c.h, std::clamp(c.s, 0.35f, 0.7f), 0.42f), white());
    S.bg.top = S.bg.bottom = bg;
    Mask *m = text_mask(FIG, 44, text);
    S.mask(0x70000, m, ax_of(m), ay_of(m), W / 2.f, H / 2.f - 20, 1, 0, readable(mix(white(), bg, 0.8f), bg), 1);
    if (E.song.state == "loading") dots(S, E.t, W / 2.f, H / 2.f + 60, white());
}

void build(Engine &E, Scene &S, int W, int H) {
    const std::string &st = E.song.state;
    if (st == "loading") return message(E, S, W, H, "Loading lyrics");
    if (st == "instrumental") return message(E, S, W, H, "Instrumental");
    if (st == "error") return message(E, S, W, H, "Couldn't load the lyrics");
    if (st != "synced" && st != "plain") return message(E, S, W, H, "No lyrics for this song");
    if (E.song.lines.empty()) return message(E, S, W, H, "No lyrics for this song");
    if (st == "plain") return style_classic(E, S, W, H);
    switch (E.style) {
    case LyStyle::Classic: style_classic(E, S, W, H); break;
    case LyStyle::Bloom: style_bloom(E, S, W, H); break;
    case LyStyle::Paper: style_paper(E, S, W, H); break;
    case LyStyle::Brutal: style_brutal(E, S, W, H); break;
    case LyStyle::Soft: style_soft(E, S, W, H); break;
    case LyStyle::Marker: style_marker(E, S, W, H); break;
    case LyStyle::Mix: style_mix(E, S, W, H); break;
    }
}

// ---------------------------------------------------------------- LVGL object
Engine *engine_of(lv_obj_t *o) { return (Engine *)lv_obj_get_user_data(o); }

// Paper with grain, as one opaque RGB565 tile: copied, not blended (a full-screen A8 grain over the
// paper cost ~230 ms a frame on the Tab5). The words lie on the grain, not under it.
const lv_image_dsc_t *paper_tile(const Bg &b) {
    // 128 x 128 (32 KB): small enough to stay in the cache while a strip is filled (the 256 x 256
    // tile missed it every row, ~0.75 ms a strip). PSRAM: internal RAM is scarce.
    static struct { lv_color_t bg{}, ink{}; uint8_t opa = 0; uint16_t *px = nullptr; size_t n = 0; lv_image_dsc_t dsc{}; } t;
    if (t.px && lv_color_eq(t.bg, b.top) && lv_color_eq(t.ink, b.grain_col) && t.opa == b.grain) return &t.dsc;
    const Mask *gm = shape_mask(GRAIN, 0);
    if (gm->failed) return nullptr;
    const Img &g = gm->img;
    if (!t.px || t.n != (size_t)g.w * g.h) {
        if (t.px) free(t.px);
        t.n = (size_t)g.w * g.h;
#ifdef HOST_BUILD
        t.px = (uint16_t *)malloc(t.n * 2);
#else
        t.px = (uint16_t *)heap_caps_malloc(t.n * 2, MALLOC_CAP_SPIRAM);
#endif
        if (!t.px) return nullptr;
    }
    t.bg = b.top, t.ink = b.grain_col, t.opa = b.grain;
    for (size_t i = 0; i < t.n; i++) t.px[i] = lv_color_to_u16(lv_color_mix(b.grain_col, b.top, (uint8_t)(g.a[i] * b.grain / 255)));
    t.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    t.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    t.dsc.header.w = (uint32_t)g.w, t.dsc.header.h = (uint32_t)g.h, t.dsc.header.stride = (uint32_t)g.w * 2;
    t.dsc.data = (const uint8_t *)t.px;
    t.dsc.data_size = (uint32_t)t.n * 2;
    return &t.dsc;
}

void blit(lv_layer_t *layer, const Item &it, const lv_area_t &coords, const lv_area_t &clip);

void draw_cb(lv_event_t *e) {
    lv_obj_t *o = lv_event_get_target_obj(e);
    Engine *E = engine_of(o);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    uint32_t t0 = us_now();
    const lv_image_dsc_t *tile = E->bg.grain && !E->bg.grad ? paper_tile(E->bg) : nullptr;
    if (tile) {   // the paper: rows copied straight from the tile (LVGL's tiled image path costs ~14 ms a screen)
        lv_draw_buf_t *db = layer->draw_buf;
        const lv_area_t &lc = layer->_clip_area;
        const int tw = (int)tile->header.w, th = (int)tile->header.h;
        const uint16_t *tp = (const uint16_t *)tile->data;
        for (int32_t y = std::max(lc.y1, a.y1); y <= std::min(lc.y2, a.y2); y++) {
            uint16_t *dr = (uint16_t *)(db->data + (size_t)(y - layer->buf_area.y1) * db->header.stride) - layer->buf_area.x1;
            const uint16_t *tr = tp + (size_t)((y - a.y1) % th) * tw;
            int32_t x = std::max(lc.x1, a.x1);
            const int32_t xe = std::min(lc.x2, a.x2);
            while (x <= xe) {
                const int tx = (x - a.x1) % tw, n = std::min<int>(tw - tx, xe - x + 1);
                memcpy(dr + x, tr + tx, (size_t)n * 2);
                x += n;
            }
        }
    } else if (E->bg.grad) {   // a vertical gradient, ordered-dithered to RGB565, a 4-pixel pattern per row
        static struct { lv_color_t top{}, bottom{}; int h = 0; std::vector<uint16_t> pat; } g;
        const int oh = a.y2 - a.y1 + 1;
        if (g.h != oh || !lv_color_eq(g.top, E->bg.top) || !lv_color_eq(g.bottom, E->bg.bottom)) {
            g.top = E->bg.top, g.bottom = E->bg.bottom, g.h = oh;
            g.pat.assign((size_t)oh * 4, 0);
            static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
            for (int y = 0; y < oh; y++) {
                const float t = oh > 1 ? (float)y / (oh - 1) : 0;
                const float rr = g.top.red + (g.bottom.red - g.top.red) * t, gg = g.top.green + (g.bottom.green - g.top.green) * t,
                            bb = g.top.blue + (g.bottom.blue - g.top.blue) * t;
                for (int x = 0; x < 4; x++) {
                    const float d = (bayer[y & 3][x] + 0.5f) / 16.f;
                    const int r5 = std::min(31, (int)(rr * 31 / 255 + d)), g6 = std::min(63, (int)(gg * 63 / 255 + d)), b5 = std::min(31, (int)(bb * 31 / 255 + d));
                    g.pat[(size_t)y * 4 + x] = (uint16_t)(r5 << 11 | g6 << 5 | b5);
                }
            }
        }
        lv_draw_buf_t *db = layer->draw_buf;
        const lv_area_t &lc = layer->_clip_area;
        const int32_t xa = std::max(lc.x1, a.x1), xb = std::min(lc.x2, a.x2);
        for (int32_t y = std::max(lc.y1, a.y1); y <= std::min(lc.y2, a.y2); y++) {
            uint16_t *dr = (uint16_t *)(db->data + (size_t)(y - layer->buf_area.y1) * db->header.stride) - layer->buf_area.x1;
            const uint16_t *pr = &g.pat[(size_t)(y - a.y1) * 4];
            int32_t x = xa;
            if (x <= xb && ((uintptr_t)(dr + x) & 3)) dr[x] = pr[(x - a.x1) & 3], x++;
            // Two pixels a store: the 4-pixel pattern is two words, alternating.
            const int ph = (x - a.x1) & 3;
            uint32_t w[2];
            w[0] = pr[ph] | (uint32_t)pr[(ph + 1) & 3] << 16, w[1] = pr[(ph + 2) & 3] | (uint32_t)pr[(ph + 3) & 3] << 16;
            uint32_t *dw = (uint32_t *)(dr + x);
            const int pairs = (xb - x + 1) / 2;
            for (int k = 0; k < pairs; k++) memcpy(dw + k, &w[k & 1], 4);   // aligned: one store
            x += pairs * 2;
            if (x <= xb) dr[x] = pr[(x - a.x1) & 3];
        }
    } else {   // one colour: two pixels a store (LVGL's fill went a pixel at a time, ~6 ns each)
        lv_draw_buf_t *db = layer->draw_buf;
        const lv_area_t &lc = layer->_clip_area;
        const uint16_t c = lv_color_to_u16(E->bg.top);
        const uint32_t w2 = c | (uint32_t)c << 16;
        const int32_t xa = std::max(lc.x1, a.x1), xb = std::min(lc.x2, a.x2);
        const int32_t ya = std::max(lc.y1, a.y1), yb = std::min(lc.y2, a.y2);
        // A clip as wide as the buffer (a 40 px strip) is one block: filled in one go, not row by row.
        if (xa == layer->buf_area.x1 && xb == layer->buf_area.x2 && db->header.stride == (uint32_t)(xb - xa + 1) * 2 && ya <= yb) {
            uint16_t *p0 = (uint16_t *)(db->data + (size_t)(ya - layer->buf_area.y1) * db->header.stride);
            size_t n = (size_t)(yb - ya + 1) * (size_t)(xb - xa + 1);
            if ((uintptr_t)p0 & 3) *p0++ = c, n--;
            uint32_t *dw = (uint32_t *)p0;
            size_t pairs = n / 2, k = 0;
            for (; k + 8 <= pairs; k += 8) {
                memcpy(dw + k, &w2, 4), memcpy(dw + k + 1, &w2, 4), memcpy(dw + k + 2, &w2, 4), memcpy(dw + k + 3, &w2, 4);
                memcpy(dw + k + 4, &w2, 4), memcpy(dw + k + 5, &w2, 4), memcpy(dw + k + 6, &w2, 4), memcpy(dw + k + 7, &w2, 4);
            }
            for (; k < pairs; k++) memcpy(dw + k, &w2, 4);
            if (n & 1) p0[n - 1] = c;
        } else
        for (int32_t y = ya; y <= yb; y++) {
            uint16_t *dr = (uint16_t *)(db->data + (size_t)(y - layer->buf_area.y1) * db->header.stride) - layer->buf_area.x1;
            int32_t x = xa;
            if (x <= xb && ((uintptr_t)(dr + x) & 3)) dr[x++] = c;
            uint32_t *dw = (uint32_t *)(dr + x);
            const int pairs = (xb - x + 1) / 2;
            for (int k = 0; k < pairs; k++) memcpy(dw + k, &w2, 4);
            x += pairs * 2;
            if (x <= xb) dr[x] = c;
        }
    }
    uint32_t t1 = us_now();
    E->acc.bg_us += t1 - t0, g_tot_bg += t1 - t0;
    E->acc.bands++;
    for (Item &it : E->items) {
        if (it.rect) {
            lv_draw_rect_dsc_t d;
            lv_draw_rect_dsc_init(&d);
            d.bg_color = it.col, d.bg_opa = it.opa, d.radius = it.radius;
            lv_area_t ar = it.area;
            lv_area_move(&ar, a.x1, a.y1);
            lv_draw_rect(layer, &d, &ar);
            continue;
        }
        lv_area_t c = it.coords, ar = it.area, cl;
        lv_area_move(&c, a.x1, a.y1);
        lv_area_move(&ar, a.x1, a.y1);
        const lv_area_t &lc = layer->_clip_area;
        cl.x1 = std::max(ar.x1, lc.x1), cl.y1 = std::max(ar.y1, lc.y1), cl.x2 = std::min(ar.x2, lc.x2), cl.y2 = std::min(ar.y2, lc.y2);
        if (cl.x1 > cl.x2 || cl.y1 > cl.y2) continue;
        uint32_t i0 = us_now();
        blit(layer, it, c, cl);
        const uint32_t di = us_now() - i0;
        (it.scale == 256 && it.rot == 0 ? E->acc.plain_us : E->acc.tf_us) += di;
        (it.scale == 256 && it.rot == 0 ? g_tot_plain : g_tot_tf) += di;
    }
    E->acc.draw_us += us_now() - t0;
    g_tot_draw += us_now() - t0;
}

// ---- the blitter
// LVGL's software transform costs ~0.3 us a pixel on the Tab5, and the blur-ins draw small blurred
// copies scaled up by 4 to 16 over whole words. Masks are single-channel and only ever recoloured,
// so a dedicated loop does it: fixed-point bilinear sampling, any scale and angle, straight into the
// RGB565 band LVGL is rendering (LVGL draws synchronously here: no OS, one software unit).
inline uint16_t blend565(uint16_t d, uint32_t fg, uint32_t a8) {
    const uint32_t a5 = (a8 * 33) >> 8;   // 0..32
    const uint32_t bg = ((uint32_t)d | ((uint32_t)d << 16)) & 0x07E0F81Fu;
    const uint32_t r = ((((fg - bg) * a5) >> 5) + bg) & 0x07E0F81Fu;
    return (uint16_t)(r | (r >> 16));
}

// One row of a plain copy: alpha sp[0..n) over dp[0..n). Four at a time where the mask is clear (the
// gaps in and between letters) or solid (the inside of big type), most of a big word's pixels.
inline void plain_row(uint16_t *dp, const uint8_t *sp, int n, uint16_t c16, uint32_t fg, uint32_t opa) {
    auto one = [&](int i) {
        const uint32_t a = sp[i];
        if (!a) return;
        const uint32_t aa = (a * opa) >> 8;
        dp[i] = aa >= 255 ? c16 : blend565(dp[i], fg, aa);
    };
    int i = 0;
    while (i < n && ((uintptr_t)(sp + i) & 3)) one(i++);
    if (opa >= 256)
        for (; i + 4 <= n; i += 4) {
            uint32_t q;
            memcpy(&q, sp + i, 4);   // aligned: one load
            if (!q) continue;
            if (q == 0xFFFFFFFFu) { dp[i] = dp[i + 1] = dp[i + 2] = dp[i + 3] = c16; continue; }
            one(i), one(i + 1), one(i + 2), one(i + 3);
        }
    else
        for (; i + 4 <= n; i += 4) {
            uint32_t q;
            memcpy(&q, sp + i, 4);
            if (!q) continue;
            one(i), one(i + 1), one(i + 2), one(i + 3);
        }
    for (; i < n; i++) one(i);
}

// One item: its image's (pivot) lands on coords' origin + pivot, scaled and turned round it.
// clip: absolute, already inside the layer's buffer.
void blit(lv_layer_t *layer, const Item &it, const lv_area_t &coords, const lv_area_t &clip) {
    lv_draw_buf_t *db = layer->draw_buf;
    const int32_t bx = layer->buf_area.x1, by = layer->buf_area.y1;
    const uint32_t dstride = db->header.stride;
    const uint8_t *src = it.img.data;
    const int w = (int)it.img.header.w, h = (int)it.img.header.h, sstride = (int)it.img.header.stride;
    const uint16_t c16 = lv_color_to_u16(it.col);
    const uint32_t fg = ((uint32_t)c16 | ((uint32_t)c16 << 16)) & 0x07E0F81Fu;
    const uint32_t opa = it.opa + (it.opa > 127);   // 0..256
    if (it.scale == 256 && it.rot == 0) {   // a plain copy at whole pixels, ink spans only
        for (int32_t y = clip.y1; y <= clip.y2; y++) {
            const int sy = y - coords.y1;
            if (sy < 0 || sy >= h) continue;
            const uint8_t *sr = src + (size_t)sy * sstride;
            uint16_t *dr = (uint16_t *)(db->data + (size_t)(y - by) * dstride) - bx;
            int32_t xa = std::max(clip.x1, coords.x1), xb = std::min(clip.x2, (int32_t)(coords.x1 + w - 1));
            if (it.rx0) xa = std::max(xa, coords.x1 + it.rx0[sy]), xb = std::min(xb, coords.x1 + it.rx1[sy] - 1);
            if (xb >= xa) plain_row(dr + xa, sr + (xa - coords.x1), xb - xa + 1, c16, fg, opa);
        }
        return;
    }
    // A quarter turn at scale 1 (a turned camera at rest): a transposed copy at whole pixels.
    if (it.scale == 256 && (it.rot == 900 || it.rot == 1800 || it.rot == 2700)) {
        // Dest (x, y) relative to the pivot -> source: 90: (dy, -dx); 180: (-dx, -dy); 270: (-dy, dx).
        const int32_t px0 = coords.x1 + it.pivot.x, py0 = coords.y1 + it.pivot.y;
        for (int32_t y = clip.y1; y <= clip.y2; y++) {
            uint16_t *dr = (uint16_t *)(db->data + (size_t)(y - by) * dstride) - bx;
            const int32_t dy = y - py0;
            for (int32_t x = clip.x1; x <= clip.x2; x++) {
                const int32_t dx = x - px0;
                int32_t sx, sy;
                if (it.rot == 900) sx = it.pivot.x + dy, sy = it.pivot.y - dx - 1;
                else if (it.rot == 1800) sx = it.pivot.x - dx - 1, sy = it.pivot.y - dy - 1;
                else sx = it.pivot.x - dy - 1, sy = it.pivot.y + dx;
                if ((uint32_t)sx >= (uint32_t)w || (uint32_t)sy >= (uint32_t)h) continue;
                const uint32_t a = src[(size_t)sy * sstride + sx];
                if (!a) continue;
                const uint32_t aa = (a * opa) >> 8;
                dr[x] = aa >= 255 ? c16 : blend565(dr[x], fg, aa);
            }
        }
        return;
    }
    // Inverse map, 16.16: dest pixel centre -> source position (pixel centres at .5), stepped in
    // integers along rows and down the clip. Each row only visits the span whose 2x2 sample touches
    // the image (solved from the two linear inequalities), so a turned word's empty corners cost
    // nothing; inside, a sample needs no bounds checks unless it straddles the image's edge.
    const float sc = it.scale / 256.f, th = it.rot * 3.14159265f / 1800, cs = cosf(th) / sc, sn = sinf(th) / sc;
    const float pxa = coords.x1 + it.pivot.x, pya = coords.y1 + it.pivot.y;
    const int32_t dudx = (int32_t)lroundf(cs * 65536), dvdx = (int32_t)lroundf(-sn * 65536);
    const int32_t dudy = (int32_t)lroundf(sn * 65536), dvdy = (int32_t)lroundf(cs * 65536);
    // From the item's corner, then whole steps to the clip: the same samples however it is clipped.
    const float dx0 = coords.x1 + 0.5f - pxa, dy0 = coords.y1 + 0.5f - pya;
    const int64_t ox = clip.x1 - coords.x1, oy = clip.y1 - coords.y1;
    int64_t urow = llroundf((it.pivot.x + cs * dx0 + sn * dy0 - 0.5f) * 65536) + dudx * ox + dudy * oy;
    int64_t vrow = llroundf((it.pivot.y - sn * dx0 + cs * dy0 - 0.5f) * 65536) + dvdx * ox + dvdy * oy;
    // k in [k0, k1] with lo <= p + d*k < hi. Solved per row and per strip, so it must be cheap: a
    // 64-bit division, and an int64 <-> float conversion, are library calls on this core (hundreds
    // of cycles); the distances here fit 32 bits (16.16 within a few thousand pixels), one hardware
    // divide each. Out of that range, the exact 64-bit way.
    auto first_ge = [](int64_t p, int64_t d, int64_t lim) -> int64_t {   // least k with p + d*k >= lim (ceil((lim - p) / d)), d > 0
        const int64_t a = lim - p;
        if (a > -INT32_MAX && a < INT32_MAX && d < INT32_MAX) {
            const int32_t a32 = (int32_t)a, d32 = (int32_t)d;
            return a32 > 0 ? (a32 - 1) / d32 + 1 : -((-a32) / d32);
        }
        const int64_t q = a / d;
        return q * d < a ? q + 1 : q;
    };
    auto span = [&](int64_t p, int64_t d, int64_t lo, int64_t hi, int32_t &k0, int32_t &k1) {
        if (d == 0) return lo <= p && p < hi;
        int64_t kmin, kmax;
        if (d > 0) kmin = first_ge(p, d, lo), kmax = first_ge(p, d, hi) - 1;
        else {   // p + d*k = p + (-d)*(-k)
            kmin = -(first_ge(p, -d, hi) - 1), kmax = -first_ge(p, -d, lo);
        }
        if (kmin > k0) k0 = (int32_t)std::min<int64_t>(kmin, INT32_MAX);
        if (kmax < k1) k1 = (int32_t)std::max<int64_t>(kmax, INT32_MIN);
        return k0 <= k1;
    };
    const int64_t ulo = -65536, uhi = (int64_t)w << 16, vlo = -65536, vhi = (int64_t)h << 16;
    const uint32_t wm1 = (uint32_t)(w - 1), hm1 = (uint32_t)(h - 1);
    for (int32_t y = clip.y1; y <= clip.y2; y++, urow += dudy, vrow += dvdy) {
        int32_t k0 = 0, k1 = clip.x2 - clip.x1;
        if (!span(urow, dudx, ulo, uhi, k0, k1) || !span(vrow, dvdx, vlo, vhi, k0, k1)) continue;
        int32_t u = (int32_t)(urow + (int64_t)dudx * k0), v = (int32_t)(vrow + (int64_t)dvdx * k0);
        uint16_t *dr = (uint16_t *)(db->data + (size_t)(y - by) * dstride) - bx + clip.x1;
        if (dvdx == 0 && dudx > 0 && dudx <= 131072) {   // no turn, half size or more (a blurred copy, a zoomed camera): the row's two source lines are fixed
            const int iv = v >> 16;
            const uint32_t fv = (uint32_t)(v >> 8) & 0xFF;
            const bool h0 = iv >= 0, h1 = iv + 1 < h;
            // Only the ink of the two lines can show: u in [(x0 - 1) << 16, x1 << 16).
            int ilo = w, ihi = 0;
            if (it.rx0) {
                if (h0 && it.rx1[iv] > it.rx0[iv]) ilo = std::min<int>(ilo, it.rx0[iv]), ihi = std::max<int>(ihi, it.rx1[iv]);
                if (h1 && it.rx1[iv + 1] > it.rx0[iv + 1]) ilo = std::min<int>(ilo, it.rx0[iv + 1]), ihi = std::max<int>(ihi, it.rx1[iv + 1]);
                if (ihi <= ilo) continue;
            } else ilo = 0, ihi = w;
            if (!span((int64_t)u, dudx, (int64_t)(ilo - 1) << 16, (int64_t)ihi << 16, k0, k1)) continue;
            u = (int32_t)(urow + (int64_t)dudx * k0);
            // The two lines blended once (internal RAM, x256), with a clear column either side:
            // each pixel is then one horizontal lerp. Blurred copies drawn 4..16x up read each
            // source pixel many times over.
            // Only the columns this clip's span reads (a 40 px strip of a 1000 px word reads ~40).
            static uint16_t row[4100];
            const int s0 = std::max(0, ilo - 1), s1 = std::min(w, ihi + 1);   // inked source columns [s0, s1)
            const int64_t ulast = (int64_t)u + (int64_t)dudx * (k1 - k0);
            const int c0 = std::max<int>(s0 - 1, u >> 16), c1 = std::min<int>(s1, (int)(ulast >> 16) + 1);   // read [c0, c1]
            if (c1 < c0 || c1 - c0 + 1 > 4100) continue;
            uint16_t *rc = row - c0;
            const uint8_t *r0 = h0 ? src + (size_t)iv * sstride : nullptr, *r1 = h1 ? src + (size_t)(iv + 1) * sstride : nullptr;
            const uint32_t gv = 256 - fv;
            const int i0 = std::max(c0, s0), i1 = std::min(c1, s1 - 1);
            for (int i = c0; i < i0; i++) rc[i] = 0;
            if (r0 && r1) for (int i = i0; i <= i1; i++) rc[i] = (uint16_t)(r0[i] * gv + r1[i] * fv);
            else if (r0) for (int i = i0; i <= i1; i++) rc[i] = (uint16_t)(r0[i] * gv);
            else if (r1) for (int i = i0; i <= i1; i++) rc[i] = (uint16_t)(r1[i] * fv);
            else for (int i = i0; i <= i1; i++) rc[i] = 0;
            for (int i = std::max(i1 + 1, c0); i <= c1; i++) rc[i] = 0;
            // u only grows: if its first and last samples fall in [c0, c1) they all do, and an opaque
            // draw needs no clamps or opacity (most of a big word: both samples solid ink).
            if (opa >= 256 && (u >> 16) >= c0 && (int)(ulast >> 16) < c1) {
                for (int32_t k = k0; k <= k1; k++, u += dudx) {
                    const int iu = u >> 16;
                    const uint32_t p0 = rc[iu], p1 = rc[iu + 1];
                    if (!(p0 | p1)) continue;
                    if ((p0 & p1) == 65280u) { dr[k] = c16; continue; }   // both 255 * 256 (the most a sample holds)
                    const uint32_t fu = (uint32_t)(u >> 8) & 0xFF;
                    const uint32_t a = (p0 * (256 - fu) + p1 * fu) >> 16;
                    if (a) dr[k] = a >= 255 ? c16 : blend565(dr[k], fg, a);
                }
                continue;
            }
            for (int32_t k = k0; k <= k1; k++, u += dudx) {
                int iu = u >> 16;
                if (iu < c0) iu = c0;
                if (iu >= c1) iu = c1 - 1;
                const uint32_t fu = (uint32_t)(u >> 8) & 0xFF;
                const uint32_t p0 = rc[iu], p1 = rc[iu + 1];
                if (!(p0 | p1)) continue;
                const uint32_t a = ((p0 * (256 - fu) + p1 * fu) >> 16) * opa >> 8;
                if (a) dr[k] = a >= 255 ? c16 : blend565(dr[k], fg, a);
            }
            continue;
        }
        for (int32_t k = k0; k <= k1; k++, u += dudx, v += dvdx) {
            const int iu = u >> 16, iv = v >> 16;   // the top-left of the 2x2 the sample falls in
            const uint32_t fu = (uint32_t)(u >> 8) & 0xFF, fv = (uint32_t)(v >> 8) & 0xFF;
            uint32_t p00, p01, p10, p11;
            if ((uint32_t)iu < wm1 && (uint32_t)iv < hm1) {
                const uint8_t *q = src + (size_t)iv * sstride + iu;
                p00 = q[0], p01 = q[1], p10 = q[sstride], p11 = q[sstride + 1];
            } else {   // the image's edge: outside is clear
                auto at = [&](int xx, int yy) -> uint32_t { return xx < 0 || yy < 0 || xx >= w || yy >= h ? 0 : src[(size_t)yy * sstride + xx]; };
                p00 = at(iu, iv), p01 = at(iu + 1, iv), p10 = at(iu, iv + 1), p11 = at(iu + 1, iv + 1);
            }
            if (!(p00 | p01 | p10 | p11)) continue;
            if ((p00 & p01 & p10 & p11) == 255 && opa >= 256) { dr[k] = c16; continue; }   // inside the ink
            const uint32_t top = p00 * (256 - fu) + p01 * fu, bot = p10 * (256 - fu) + p11 * fu;
            const uint32_t a = ((top * (256 - fv) + bot * fv) >> 16) * opa >> 8;
            if (a) dr[k] = a >= 255 ? c16 : blend565(dr[k], fg, a);
        }
    }
}

// The view paints every pixel it owns: LVGL need not draw what lies under it (the Now Playing page under it).
void cover_cb(lv_event_t *e) {
    lv_obj_t *o = lv_event_get_target_obj(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    // lv_event_set_cover_res() only makes the answer weaker, and lv_obj has already said NOT_COVER
    // (no background style): set it outright.
    auto *info = (lv_cover_check_info_t *)lv_event_get_param(e);
    const lv_area_t *c = info->area;
    if (info->res != LV_COVER_RES_MASKED && c->x1 >= a.x1 && c->y1 >= a.y1 && c->x2 <= a.x2 && c->y2 <= a.y2) info->res = LV_COVER_RES_COVER;
}

void delete_cb(lv_event_t *e) {
    lv_obj_t *o = lv_event_get_target_obj(e);
    delete engine_of(o);
    lv_obj_set_user_data(o, nullptr);
}

}  // namespace

float ly_contrast(lv_color_t a, lv_color_t b) { return contrast(a, b); }

lv_obj_t *lyrics_create(lv_obj_t *parent) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(o, new Engine());
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(o, cover_cb, LV_EVENT_COVER_CHECK, nullptr);
    lv_obj_add_event_cb(o, delete_cb, LV_EVENT_DELETE, nullptr);
    return o;
}

void lyrics_set(lv_obj_t *o, const Song &song, LyStyle style, lv_color_t cover) {
    Engine *E = engine_of(o);
    if (!E) return;
    E->song = song;
    prepare(E->song);
    E->style = style;
    E->cover = cover;
    reset_style_state(*E);
}

void lyrics_set_style(lv_obj_t *o, LyStyle style) {
    Engine *E = engine_of(o);
    if (!E || E->style == style) return;
    E->style = style;
    reset_style_state(*E);
}

void lyrics_set_cover(lv_obj_t *o, lv_color_t cover) {
    Engine *E = engine_of(o);
    if (!E || lv_color_eq(E->cover, cover)) return;
    E->cover = cover;
    E->full = true;
}

LyStyle lyrics_style(lv_obj_t *o) {
    Engine *E = engine_of(o);
    return E ? E->style : LyStyle::Classic;
}

LyStats lyrics_stats(lv_obj_t *o) {
    Engine *E = engine_of(o);
    return E ? E->stats : LyStats{};
}

void lyrics_tick(lv_obj_t *o, int32_t pos) {
    Engine *E = engine_of(o);
    if (!E) return;
    const uint32_t tick0 = us_now();
    struct Tot { uint32_t t0; ~Tot() { g_tot_tick += us_now() - t0; } } tot{tick0};
    const uint32_t now = lv_tick_get();
    E->dt = E->last_tick ? std::clamp((now - E->last_tick) / 1000.f, 0.001f, 0.1f) : 1 / 30.f;
    E->last_tick = now;
    // A jump (seek, a new song) drops the per-line layouts' animation state but keeps layouts.
    if (E->last_t != INT32_MIN && (pos < E->last_t - 400 || pos > E->last_t + 3000)) E->scroll_init = false, E->block_line = -1, E->cam_line = -1;
    E->t = pos;
    E->last_t = pos;
    g_frame++;
    g_made = 0, g_make_us = 0, g_baked = 0, g_fail_tick = 0;
    if (E->acc.bands) E->drawn = E->acc, E->acc = {};   // a frame was drawn since the last tick
    // Kept layouts point at their masks: they stay in the cache as long as the layout does.
    for (auto &l : E->layouts) for (auto &w : l.second.w) if (w.m) w.m->used = g_frame;
    for (auto &l : E->cards) for (auto &w : l.second.w) if (w.m) w.m->used = g_frame;
    lv_obj_update_layout(o);
    const int W = lv_obj_get_width(o), H = lv_obj_get_height(o);
    if (W <= 0 || H <= 0) return;
    Scene S;
    S.items.reserve(E->items.size() + 8);
    const uint32_t b0 = us_now();
    build(*E, S, W, H);
    g_tot_build += us_now() - b0;
    // Layouts no style used this tick go, and their masks are no longer kept for them: a line
    // gone by gives its memory back (the masks were kept until now, so nothing points at a freed one).
    for (auto it = E->layouts.begin(); it != E->layouts.end();) it = it->second.touched != g_frame ? E->layouts.erase(it) : std::next(it);
    for (auto it = E->cards.begin(); it != E->cards.end();) it = it->second.touched != g_frame ? E->cards.erase(it) : std::next(it);
    lv_area_t oa;
    lv_obj_get_coords(o, &oa);
    auto inval = [&](lv_area_t ar) {
        lv_area_move(&ar, oa.x1, oa.y1);
        lv_obj_invalidate_area(o, &ar);
    };
    // What changed since the last tick: both lists sorted by id and merged (no allocations: the
    // vectors are kept).
    auto &cur = E->cur;
    cur.clear();
    for (const Item &it : S.items) cur.push_back({it.id, it.sig, it.area});
    std::stable_sort(cur.begin(), cur.end(), [](const Engine::Prev &x, const Engine::Prev &y) { return x.id < y.id; });
    if (E->full || g_force_full || !(S.bg == E->bg)) {
        lv_obj_invalidate(o);
        E->full = false;
    } else {
        size_t i = 0, j = 0;
        const auto &pv = E->prev;
        while (i < cur.size() || j < pv.size()) {
            if (j >= pv.size() || (i < cur.size() && cur[i].id < pv[j].id)) inval(cur[i++].area);         // new
            else if (i >= cur.size() || pv[j].id < cur[i].id) inval(pv[j++].area);                          // gone
            else {                                                                                            // kept
                if (cur[i].sig != pv[j].sig) inval(cur[i].area), inval(pv[j].area);
                i++, j++;
            }
        }
    }
    E->prev.swap(cur);
    E->bg = S.bg;
    E->items = std::move(S.items);
    evict();
    E->stats = E->drawn;
    E->stats.masks_made = g_made, E->stats.items = (uint32_t)E->items.size(), E->stats.cache_kb = (uint32_t)(g_mask_bytes / 1024), E->stats.make_us = g_make_us;
    E->stats.fails = g_fail_tick, E->stats.fails_total = g_tot_fail_draw, E->stats.fail_makes = g_tot_fail_make;
}

void ly_force_full(bool on) { g_force_full = on; }

void ly_release() {
    g_masks.clear();
    g_mask_bytes = 0;
}

void ly_totals(uint64_t t[7]) { t[0] = g_tot_tick, t[1] = g_tot_draw, t[2] = g_tot_make, t[3] = g_tot_bg, t[4] = g_tot_plain, t[5] = g_tot_tf, t[6] = g_tot_build; }

// Debug: the blitter's cost per drawn pixel by path, into a 40 x 360 strip like strip mode's.
std::string ly_blitbench() {
    const int BW = 40, BH = 360;
#ifdef HOST_BUILD
    uint16_t *buf = (uint16_t *)malloc(BW * BH * 2);
#else
    uint16_t *buf = (uint16_t *)heap_caps_malloc(BW * BH * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint16_t *)heap_caps_malloc(BW * BH * 2, MALLOC_CAP_SPIRAM);   // reported: "buf_psram"
#endif
    if (!buf) return "{\"error\":\"no buffer\"}";
    g_frame++;
    Mask *m = text_mask(FIG, 200, "Benchmark");
    m->used = g_frame;
    make_blur(*m, 1);
    lv_draw_buf_t db{};
    db.data = (uint8_t *)buf, db.header.stride = BW * 2;
    lv_layer_t layer{};
    layer.draw_buf = &db, layer.buf_area = {0, 0, BW - 1, BH - 1}, layer._clip_area = layer.buf_area;
    std::string out = "{";
#ifndef HOST_BUILD
    {
        char b[160];
        snprintf(b, sizeof b, "\"buf_psram\":%d,\"int_free\":%u,\"int_block\":%u,\"masks\":%u", esp_ptr_external_ram(buf) ? 1 : 0,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), (unsigned)g_masks.size());
        out += b;
    }
#endif
    struct V { const char *name; float s, rot; int layer; } vs[] = {{"plain", 1, 0, 0}, {"scale1.3", 1.3f, 0, 0}, {"scale0.8", 0.8f, 0, 0}, {"scale2.5", 2.5f, 0, 0},
                                                                  {"blur", 1.f, 0, 2}, {"rot5", 1, 5, 0}, {"rot5s1.3", 1.3f, 5, 0}, {"rot90", 1, 90, 0}};
    for (auto &v : vs) {
        uint64_t us = 0, px = 0, cold = 0, cpx = 0;
        for (int k = 0; k < 24; k++) {
            Scene S;
            const float x = 20 + (k - 12) * 40.f, y = BH / 2.f;
            if (v.layer == 2) S.image(1, m->blur[1], ax_of(m) / m->div[1] + m->bpad[1], ay_of(m) / m->div[1] + m->bpad[1], x, y, v.s * m->div[1], v.rot, white(), 1);
            else S.image(1, m->img, ax_of(m), ay_of(m), x, y, v.s, v.rot, white(), 1);
            if (S.items.empty()) continue;
            const Item &it = S.items[0];
            lv_area_t cl;
            cl.x1 = std::max<int32_t>(it.area.x1, 0), cl.y1 = std::max<int32_t>(it.area.y1, 0), cl.x2 = std::min<int32_t>(it.area.x2, BW - 1), cl.y2 = std::min<int32_t>(it.area.y2, BH - 1);
            if (cl.x1 > cl.x2 || cl.y1 > cl.y2) continue;
            const uint32_t t0 = us_now();
            blit(&layer, it, it.coords, cl);
            const uint32_t t1 = us_now();
            for (int rep = 0; rep < 4; rep++) blit(&layer, it, it.coords, cl);
            us += us_now() - t1, cold += t1 - t0;
            const uint64_t n = (uint64_t)(cl.x2 - cl.x1 + 1) * (cl.y2 - cl.y1 + 1);
            px += 4 * n, cpx += n;
        }
        char b[128];
        snprintf(b, sizeof b, "%s\"%s\":[%.1f,%.1f,%u]", out.size() > 1 ? "," : "", v.name, cpx ? cold * 1000.0 / cpx : 0.0, px ? us * 1000.0 / px : 0.0, (unsigned)cpx);
        out += b;
    }
    {   // baselines: a plain store loop into the strip, and a byte-read loop over the mask (PSRAM)
        const uint32_t t0 = us_now();
        for (int rep = 0; rep < 8; rep++)
            for (int i = 0; i < BW * BH; i++) buf[i] = (uint16_t)(i + rep);
        const uint32_t t1 = us_now();
        uint32_t sum = 0;
        const uint8_t *a = m->img.a.data();
        const size_t n = std::min<size_t>(m->img.a.size(), 256 * 1024);
        for (size_t i = 0; i < n; i++) sum += a[i];
        const uint32_t t2 = us_now();
        for (size_t i = 0; i < n; i++) sum += a[i];
        const uint32_t t3 = us_now();
        char b[200];
        snprintf(b, sizeof b, ",\"store\":%.2f,\"read_cold\":%.2f,\"read_hot\":%.2f,\"sum\":%u,\"mask\":\"%dx%d\"", (t1 - t0) * 1000.0 / (8.0 * BW * BH),
                 (t2 - t1) * 1000.0 / n, (t3 - t2) * 1000.0 / n, (unsigned)(sum & 0xFF), m->img.w, m->img.h);
        out += b;
    }
    free(buf);
    return out + "}";
}

}  // namespace ui
