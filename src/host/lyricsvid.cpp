// Headless lyric-animation renderer: plays a lyr fixture through a style at 30 fps in LVGL's
// DIRECT mode (only invalidated areas are redrawn, like the device, so a missed invalidation
// shows up as a smear) and writes PPM frames.
//   .pio/build/lyricsvid/program song.json cover.rgb565 out_dir style start_ms seconds [fps]
// song.json may be fixture:1 or fixture:2, the Tab5's made-up songs (sp fixture N).
// cover.rgb565: 480x480 little-endian RGB565. style: 0..5 (lyrics.h) or a name.
// out_dir "-" renders without writing; "pipe" writes raw RGB565 LE frames to stdout for
// ffmpeg -f rawvideo -pix_fmt rgb565le -s 1280x720 (the summary then goes to stderr).
// tools/lyricsvid.sh wraps it and encodes an MP4; tools/lyricsgrid.py stacks every style.
#include "lyrics.h"
#include "nowplaying.h"
#include "src/display/lv_display_private.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

static const int W = 1280, H = 720;
static std::vector<uint16_t> frame(W *H);
static uint32_t now_ms = 0;

static void flush(lv_display_t *d, const lv_area_t *, uint8_t *) { lv_display_flush_ready(d); }

// LY_STRIPS=1: redraw in 40 px column strips (as the Tab5 deck did), each
// spanning the rows its invalid areas cover: the drawing must give the same pixels clipped.
static void strips(lv_event_t *e) {
    lv_display_t *d = (lv_display_t *)lv_event_get_target(e);
    int y1[32], y2[32];
    for (int g = 0; g < 32; g++) y1[g] = H, y2[g] = -1;
    for (uint32_t i = 0; i < d->inv_p; i++) {
        if (d->inv_area_joined[i]) continue;
        const lv_area_t &a = d->inv_areas[i];
        for (int g = std::max(0, (int)a.x1 / 40); g <= std::min(31, (int)a.x2 / 40); g++) y1[g] = std::min(y1[g], (int)a.y1), y2[g] = std::max(y2[g], (int)a.y2);
    }
    uint32_t n = 0;
    for (int g = 0; g < 32; g++)
        if (y2[g] >= 0) d->inv_areas[n] = {g * 40, y1[g], g * 40 + 39, y2[g]}, d->inv_area_joined[n] = 0, n++;
    d->inv_p = n;
}

static void write_ppm(const std::string &path) {
    FILE *f = fopen(path.c_str(), "wb");
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    std::vector<uint8_t> rgb(W * H * 3);
    for (int i = 0; i < W * H; i++) {
        uint16_t p = frame[i];
        uint8_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
        rgb[i * 3] = (r << 3) | (r >> 2), rgb[i * 3 + 1] = (g << 2) | (g >> 4), rgb[i * 3 + 2] = (b << 3) | (b >> 2);
    }
    fwrite(rgb.data(), 1, rgb.size(), f);
    fclose(f);
}

static std::string slurp(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "can't read %s\n", p); exit(1); }
    std::string s;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}

int main(int argc, char **argv) {
    if (argc < 7) { fprintf(stderr, "usage: program song.json cover.rgb565 out style start_ms seconds [fps]\n"); return 2; }
    std::string json = strncmp(argv[1], "fixture:", 8) ? slurp(argv[1]) : "", cover = slurp(argv[2]), out = argv[3];
    int style = -1;
    for (int i = 0; i < ui::LY_STYLES; i++) if (!strcasecmp(argv[4], ui::ly_style_name((ui::LyStyle)i))) style = i;
    if (style < 0) style = atoi(argv[4]);
    const int start = atoi(argv[5]), fps = argc > 7 ? atoi(argv[7]) : 30;
    const int frames = (int)(atof(argv[6]) * fps);
    const bool pipe = out == "pipe";
    if (!pipe && out != "-") mkdir(out.c_str(), 0755);

    lv_init();
    lv_tick_set_cb([]() -> uint32_t { return now_ms; });
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, frame.data(), nullptr, frame.size() * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush);
    if (getenv("LY_STRIPS")) lv_display_add_event_cb(disp, strips, LV_EVENT_REFR_START, nullptr);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    ui::Song song;
    if (!strncmp(argv[1], "fixture:", 8)) song = ui::ly_fixture(atoi(argv[1] + 8));   // the Tab5's made-up songs (sp fixture N)
    else if (!ui::parse_lyr(json.data(), json.size(), song)) { fprintf(stderr, "bad lyr json\n"); return 1; }
    else song.dur = 202000;
    lv_color_t c = cover.size() >= 480 * 480 * 2 ? ui::ly_cover_colour((const uint16_t *)cover.data(), 480, 480) : lv_color_hex(0x535353);
    lv_obj_t *ly = ui::lyrics_create(scr);
    ui::lyrics_set(ly, song, (ui::LyStyle)style, c);
    double tick_us = 0, render_us = 0, worst = 0;
    uint32_t made = 0, max_made = 0, max_make_us = 0;
    int fail_frames = 0, multi = 0;
    const bool full_redraw = getenv("LY_FULL") != nullptr;
    for (int f = 0; f < frames; f++) {
        now_ms = (uint32_t)(f * 1000 / fps) + 1;
        auto t0 = std::chrono::steady_clock::now();
        ui::lyrics_tick(ly, start + f * 1000 / fps);
        auto t1 = std::chrono::steady_clock::now();
        if (full_redraw) lv_obj_invalidate(scr);   // LY_FULL=1: every frame drawn whole, the reference for missed invalidations
        lv_timer_handler();
        lv_refr_now(disp);
        auto t2 = std::chrono::steady_clock::now();
        double a = std::chrono::duration<double, std::micro>(t1 - t0).count(), b = std::chrono::duration<double, std::micro>(t2 - t1).count();
        tick_us += a, render_us += b, worst = std::max(worst, a + b);
        made += ui::lyrics_stats(ly).masks_made;
        if (getenv("LY_MAKELOG")) fprintf(stderr, "-- frame %d t=%d made %u\n", f, start + f * 1000 / fps, ui::lyrics_stats(ly).masks_made);
        max_made = std::max(max_made, ui::lyrics_stats(ly).masks_made), multi += ui::lyrics_stats(ly).masks_made > 1;
        max_make_us = std::max(max_make_us, ui::lyrics_stats(ly).make_us);
        if (ui::lyrics_stats(ly).fails) fail_frames++;
        char name[64];
        snprintf(name, sizeof name, "/f%05d.ppm", f);
        if (pipe) fwrite(frame.data(), 2, frame.size(), stdout);
        else if (out != "-") write_ppm(out + name);   // "-": time it, write nothing
    }
    ui::LyStats st = ui::lyrics_stats(ly);
    fprintf(stderr, "failed draws %u (frames with one: %d), failed makes %u; most made in a frame %u (frames with 2+: %d), longest make %.1f ms\n",
            st.fails_total, fail_frames, st.fail_makes, max_made, multi, max_make_us / 1000.0);
    fprintf(pipe ? stderr : stdout, "%s: %d frames, tick %.2f ms, render %.2f ms avg, worst %.1f ms, masks made %u, cache %u KB, cover #%06x\n",
           ui::ly_style_name((ui::LyStyle)style), frames, tick_us / frames / 1000, render_us / frames / 1000, worst / 1000, made,
           st.cache_kb, lv_color_to_u32(c) & 0xFFFFFF);
    return 0;
}
