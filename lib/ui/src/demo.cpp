#include "demo.h"
#include "nowplaying.h"
#include <cmath>
#ifndef TAB5_DUMMY
#define TAB5_DUMMY 0
#endif
#if TAB5_DUMMY
#include "dummy_cover.h"
#include "dummy_song.h"
#include "lrclib.h"
#endif

namespace ui {

namespace {

struct Meta { const char *id, *title, *artist, *album, *device; };
#if TAB5_DUMMY   // the dummy build: one real song, looped
constexpr int kSongs = 1;
constexpr int32_t kDummyMs = 129720;
const Meta kMeta[1] = {{"demo:stackchan-on-my-desk", "StackChan on My Desk", "blossom who", "StackChan on My Desk", "Tab5"}};
#else
constexpr int kSongs = 2;
const Meta kMeta[2] = {
    {"demo:neon-skies", "Neon Skies", "The Made-Up Band", "Midnight Run", "Demo"},
    {"demo:starlight", "별빛 아래 (Under Starlight)", "Kei & Mirai", "夜空に (Night Sky)", "Demo"},
};
#endif

// The made-up covers, drawn here (the same every run): a striped sun over a purple sky for the
// first song, a crescent moon and stars over a night sky for the second. The dummy's
// cover is a photo of StackChan (include/dummy_cover.h).
float smooth(float e0, float e1, float x) {
    const float t = std::min(1.0f, std::max(0.0f, (x - e0) / (e1 - e0)));
    return t * t * (3 - 2 * t);
}
struct Rgb { float r, g, b; };
Rgb hex(uint32_t c) { return {(float)((c >> 16) & 255), (float)((c >> 8) & 255), (float)(c & 255)}; }
Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
uint16_t rgb565(Rgb c) {
    auto q = [](float v, int bits) { return (int)std::min(255.0f, std::max(0.0f, v)) >> (8 - bits); };
    return (uint16_t)(q(c.r, 5) << 11 | q(c.g, 6) << 5 | q(c.b, 5));
}

std::shared_ptr<const std::vector<uint16_t>> cover(int which, int n) {
    auto px = std::make_shared<std::vector<uint16_t>>((size_t)n * n);
    const float aa = 1.5f / n;   // a pixel and a half of soft edge
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            const float u = (x + 0.5f) / n, v = (y + 0.5f) / n;
            Rgb c;
            if (which == 0) {
                c = mix(hex(0x2B1055), hex(0xE0457B), smooth(0.0f, 1.0f, v));
                const float dx = u - 0.5f, dy = v - 0.52f, d = std::sqrt(dx * dx + dy * dy);
                float sun = 1 - smooth(0.30f - aa, 0.30f, d);
                if (v > 0.52f) {   // the stripes cut through the lower half, wider further down
                    const float k = (v - 0.52f) / 0.3f, band = std::fmod((v - 0.52f) * 22.0f, 1.0f);
                    sun *= smooth(0.12f + 0.5f * k - 0.04f, 0.12f + 0.5f * k, band);
                }
                c = mix(c, mix(hex(0xFFD166), hex(0xF6469A), smooth(0.22f, 0.82f, v)), sun);
                c = mix(c, hex(0x1A0B33), smooth(0.83f, 0.83f + aa, v) * 0.85f);   // the ground
            } else {
                c = mix(hex(0x0D1236), hex(0x1FB8A6), smooth(0.1f, 1.3f, v));
                // stars: one per cell, at a made-up place in it, some brighter
                const int cells = 14, cx = (int)(u * cells), cy = (int)(v * cells);
                uint32_t h = (uint32_t)(cx * 73856093u) ^ (uint32_t)(cy * 19349663u);
                h = h * 1103515245u + 12345u;
                const float sx = (cx + 0.2f + 0.6f * ((h >> 8) & 255) / 255.0f) / cells, sy = (cy + 0.2f + 0.6f * ((h >> 16) & 255) / 255.0f) / cells;
                const float r = (1.0f + ((h >> 4) & 3)) / n, ds = std::sqrt((u - sx) * (u - sx) + (v - sy) * (v - sy));
                c = mix(c, hex(0xFFFFFF), (1 - smooth(r, r + aa, ds)) * (v < 0.75f ? 0.9f : 0.3f));
                // the moon: a disc with a darker disc taken out of it
                const float m1 = std::sqrt((u - 0.66f) * (u - 0.66f) + (v - 0.34f) * (v - 0.34f));
                const float m2 = std::sqrt((u - 0.73f) * (u - 0.73f) + (v - 0.29f) * (v - 0.29f));
                const float moon = (1 - smooth(0.17f - aa, 0.17f, m1)) * smooth(0.15f - aa, 0.15f, m2);
                c = mix(c, hex(0xFFF4D6), moon);
            }
            (*px)[(size_t)y * n + x] = rgb565(c);
        }
    return px;
}

int32_t position(const Demo &d, uint32_t now) {
    return d.playing ? d.pos + (int32_t)(now - d.pos_at) : d.pos;
}

void go(Demo &d, int track, uint32_t now) {
    d.track = (track + kSongs) % kSongs;
    d.pos = 0, d.pos_at = now;
}

}  // namespace

void demo_start(Demo &d, uint32_t now) {
    for (int i = 0; i < kSongs; i++) {
        if (d.songs[i].lines.empty()) {
#if TAB5_DUMMY
            lrclib::Lyrics l;
            l.lines = lrclib::parse_lrc(kDummyLrc), l.state = "synced";
            const std::string m = lrclib::lyr_message(kMeta[i].id, l, kDummyMs);
            parse_lyr(m.data(), m.size(), d.songs[i]);
            d.songs[i].dur = kDummyMs;
#else
            d.songs[i] = ly_fixture(i + 1);
#endif
            d.songs[i].id = kMeta[i].id;
        }
        if (!d.covers[i]) {
#if TAB5_DUMMY
            d.covers[i] = std::make_shared<const std::vector<uint16_t>>(kDummyCover, kDummyCover + 600 * 600);
#else
            d.covers[i] = cover(i, 600);
#endif
            const lv_color_t c = ly_cover_colour(d.covers[i]->data(), 600, 600);
            d.colours[i] = (uint32_t)c.red << 16 | (uint32_t)c.green << 8 | c.blue;
        }
    }
    d.playing = true;
    go(d, 0, now);
}

bool demo_state(Demo &d, SpState &s, uint32_t now) {
    if (position(d, now) >= d.songs[d.track].dur) go(d, d.track + 1, now);   // the next song when one ends
    const Meta &m = kMeta[d.track];
    const bool changed = s.id != m.id;
    s.known = s.ok = true;
    s.err.clear(), s.hint.clear();
    s.id = m.id, s.title = m.title, s.artist = m.artist, s.album = m.album, s.device = m.device;
    s.dur = d.songs[d.track].dur;
    s.pos = position(d, now), s.pos_at = now;
    s.playing = d.playing;
    s.art = s.cover_id = (uint32_t)d.track + 1;
    s.cover = d.covers[d.track], s.cover_w = s.cover_h = 600;
    s.colour = d.colours[d.track];
    return changed;
}

void demo_command(Demo &d, const std::string &cmd, int ms, uint32_t now) {
    if (cmd == "playpause") d.pos = position(d, now), d.pos_at = now, d.playing = !d.playing;
    else if (cmd == "next") go(d, d.track + 1, now);
    else if (cmd == "prev") position(d, now) > 3000 ? go(d, d.track, now) : go(d, d.track - 1, now);
    else if (cmd == "seek") d.pos = std::max<int32_t>(0, std::min<int32_t>(ms, d.songs[d.track].dur)), d.pos_at = now;
}

}  // namespace ui
