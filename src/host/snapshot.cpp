// Headless renderer: every screen of the app at 1280x720, as PNGs (via PPM) for review.
//   .pio/build/snapshot/program [out_dir]      default out/
// The setup screens with made-up addresses, the player and the lyrics playing the demo songs.
#include "demo.h"
#include "nowplaying.h"
#include "setup.h"
#include <cstdio>
#include <string>
#include <sys/stat.h>
#include <vector>

static const int W = 1280, H = 720;
static std::vector<uint16_t> frame(W *H);
static uint32_t now_ms = 1000;

static void flush(lv_display_t *d, const lv_area_t *, uint8_t *) { lv_display_flush_ready(d); }

static void write_ppm(const std::string &path) {
    FILE *f = fopen(path.c_str(), "wb");
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    std::vector<uint8_t> rgb(W * H * 3);
    for (int i = 0; i < W * H; i++) {
        const uint16_t p = frame[i];
        const uint8_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
        rgb[i * 3] = (r << 3) | (r >> 2), rgb[i * 3 + 1] = (g << 2) | (g >> 4), rgb[i * 3 + 2] = (b << 3) | (b >> 2);
    }
    fwrite(rgb.data(), 1, rgb.size(), f);
    fclose(f);
}

int main(int argc, char **argv) {
    const std::string out = argc > 1 ? argv[1] : "out";
    mkdir(out.c_str(), 0755);
    lv_init();
    lv_tick_set_cb([]() -> uint32_t { return now_ms; });
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, frame.data(), nullptr, frame.size() * 2, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(disp, flush);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    auto shot = [&](const std::string &name, uint32_t advance = 500) {
        for (uint32_t t = 0; t < advance; t += 33) now_ms += 33, ui::ui_sp_tick(now_ms), lv_timer_handler();
        lv_refr_now(disp);
        const std::string path = out + "/" + name + ".ppm";
        write_ppm(path);
        printf("%s\n", path.c_str());
    };
    auto fresh = [&] {
        ui::ui_sp_open_lyrics(false);
        lv_obj_clean(scr);
        ui::sp_attach(scr, {});
    };

    ui::SetupView v;
    v.ssid = "Home Wi-Fi", v.ip = "192.168.1.42", v.ap = "Tab5-Spotify-3C9A", v.ap_pass = "48213905";
    const struct { ui::SetupView::Kind kind; const char *name; bool client, demo; const char *note; } setups[] = {
        {ui::SetupView::Starting, "1-starting", false, false, ""},
        {ui::SetupView::Joining, "2-joining", false, false, ""},
        {ui::SetupView::Hotspot, "3-hotspot", false, false, ""},
        {ui::SetupView::Login, "4-login-new", false, false, ""},
        {ui::SetupView::Login, "5-login-expired", true, false, "Spotify login expired: log in again"},
        {ui::SetupView::Login, "5-login-app-gone", true, false, "Spotify no longer has this app: make a new one"},
        {ui::SetupView::Settings, "6-settings", true, true, ""},
    };
    for (auto &s : setups) {
        fresh();
        ui::SetupView x = v;
        x.kind = s.kind, x.has_client_id = s.client, x.logged_in = s.client, x.demo = s.demo, x.note = s.note;
        if (s.kind == ui::SetupView::Hotspot) x.ip = "192.168.4.1";   // the hotspot's own address, as on the device
        ui::setup_page(scr, x, {});
        shot(s.name);
    }

    // The player: nothing playing, then each demo song, then the lyrics open.
    ui::SpState st;
    st.known = true, st.err = "Nothing playing", st.hint = "Play something on Spotify: a phone, a computer or a speaker";
    fresh();
    ui::sp_page(scr, 0, 0, W, H, 0, st, false);
    ui::ui_sp(st);
    shot("7-nothing-playing");

    ui::Demo demo;
    ui::demo_start(demo, now_ms);
    for (int track = 0; track < 2; track++) {
        if (track) ui::demo_command(demo, "next", 0, now_ms);
        ui::demo_command(demo, "seek", track ? 40000 : 23500, now_ms);
        (void)ui::demo_state(demo, st, now_ms);   // lyrics sent below for every shot
        fresh();
        ui::sp_page(scr, 0, 0, W, H, 0, st, false);
        ui::ui_sp(st);
        ui::ui_sp_lyrics(demo.songs[demo.track]);
        shot(std::string("8-player-") + std::to_string(track + 1));
        ui::ui_sp_open_lyrics(true);
        shot(std::string("9-lyrics-") + std::to_string(track + 1), 1500);
    }
    return 0;
}
