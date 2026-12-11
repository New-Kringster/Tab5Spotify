// Tab5 Spotify: boot, the UI task, and the serial console.
//
// Two tasks do the work. The network task (net.cpp, core 0) owns Wi-Fi, the setup page, Spotify and
// LRCLIB, and hands the UI messages: the player as an sp message, covers as JPEG, lyrics as a lyr
// message. The UI task (here, core 1) owns LVGL: it decodes covers with the P4's JPEG engine, picks
// the screen (setup or player) from the network task's status, plays the demo, and runs the
// console's commands between frames.
#include <Arduino.h>
#include <M5Unified.h>
#include <driver/jpeg_decode.h>
#include <esp_heap_caps.h>
#include <esp_rom_sys.h>

#include "big.h"
#include "console.h"
#include "demo.h"
#include "display.h"
#include "lyrics.h"
#include "net.h"
#include "nowplaying.h"
#include "setup.h"

namespace {

using console::logf;

constexpr size_t kLyricsRegion = 10u << 20;   // the lyrics' mask cache (big.h): up to 9 MB of masks

ui::SpState sp;           // the player as the page shows it
ui::Demo demo;
bool demoOn = false;
bool settingsOpen = false;
bool wantBuild = false;   // rebuild the screen next pass: never from inside an LVGL event (it deletes the target)
net::Status shown;        // the status the screen was built for
bool built = false;
enum class Screen { None, Setup, Player } screen = Screen::None;

// --- Covers -----------------------------------------------------------------------------------

// A decoded cover waits here until an sp message names its id.
struct Cover { uint32_t id = 0; std::shared_ptr<const std::vector<uint16_t>> px; int w = 0, h = 0; uint32_t colour = 0x535353; };
Cover artNext;
jpeg_decoder_handle_t jpegDec = nullptr;
uint8_t *jpegIn = nullptr;
size_t jpegInCap = 0;

bool decodeCover(const uint8_t *jpg, size_t n, Cover &out, const char *&err) {
    const uint32_t t0 = micros();
    if (!jpegDec) {
        jpeg_decode_engine_cfg_t ec = {};
        ec.timeout_ms = 200;
        if (jpeg_new_decoder_engine(&ec, &jpegDec) != ESP_OK) { jpegDec = nullptr; err = "no JPEG engine"; return false; }
    }
    jpeg_decode_picture_info_t info = {};
    if (jpeg_decoder_get_info(jpg, n, &info) != ESP_OK || !info.width || !info.height || info.width > 640 || info.height > 640) {
        err = "not a JPEG the engine takes";
        return false;
    }
    // The engine writes whole MCUs: 16 px blocks for 4:2:0.
    const uint32_t w = (info.width + 15) & ~15u, h = (info.height + 15) & ~15u;
    if (n > jpegInCap) {
        if (jpegIn) heap_caps_free(jpegIn);
        jpeg_decode_memory_alloc_cfg_t c = {JPEG_DEC_ALLOC_INPUT_BUFFER};
        jpegIn = (uint8_t *)jpeg_alloc_decoder_mem(n + 4096, &c, &jpegInCap);
        if (!jpegIn) { jpegInCap = 0; err = "no memory for the JPEG"; return false; }
    }
    size_t outCap = 0;
    jpeg_decode_memory_alloc_cfg_t c = {JPEG_DEC_ALLOC_OUTPUT_BUFFER};
    uint8_t *jpegOut = (uint8_t *)jpeg_alloc_decoder_mem((size_t)w * h * 2, &c, &outCap);
    if (!jpegOut) { err = "no memory for the pixels"; return false; }
    memcpy(jpegIn, jpg, n);
    jpeg_decode_cfg_t dc = {};
    dc.output_format = JPEG_DECODE_OUT_FORMAT_RGB565;
    dc.rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR;   // little-endian RGB565, as LVGL draws it
    dc.conv_std = JPEG_YUV_RGB_CONV_STD_BT601;
    uint32_t got = 0;
    const bool ok = jpeg_decoder_process(jpegDec, &dc, jpegIn, n, jpegOut, outCap, &got) == ESP_OK;
    if (ok) {   // crop the MCU padding away into the cover's own buffer
        auto px = std::make_shared<std::vector<uint16_t>>((size_t)info.width * info.height);
        const uint16_t *src = (const uint16_t *)jpegOut;
        for (uint32_t y = 0; y < info.height; y++) memcpy(px->data() + (size_t)y * info.width, src + (size_t)y * w, info.width * 2);
        out.w = info.width, out.h = info.height;
        const lv_color_t col = ui::ly_cover_colour(px->data(), out.w, out.h);
        out.colour = (uint32_t)col.red << 16 | (uint32_t)col.green << 8 | col.blue;
        out.px = px;
    } else {
        err = "decode failed (a progressive JPEG?)";
    }
    heap_caps_free(jpegOut);
    if (ok) logf("ui: cover %08lx %dx%d from %u bytes in %lu us, colour #%06lx", (unsigned long)out.id, out.w, out.h, (unsigned)n,
                 (unsigned long)(micros() - t0), (unsigned long)out.colour);
    return ok;
}

// The sp names a cover: show it if it is the one waiting, drop the old one if the track has none.
void pickCover() {
    if (sp.art == sp.cover_id) return;
    if (sp.art && artNext.id == sp.art) {
        sp.cover = artNext.px, sp.cover_w = artNext.w, sp.cover_h = artNext.h, sp.cover_id = artNext.id, sp.colour = artNext.colour;
    } else if (!sp.art) {
        sp.cover.reset(), sp.cover_w = sp.cover_h = 0, sp.cover_id = 0, sp.colour = 0x535353;
    }
}

// --- Screens ------------------------------------------------------------------------------------

void setDemo(bool on);

void command(const std::string &cmd, int ms) {
    if (demoOn) {
        ui::demo_command(demo, cmd, ms, lv_tick_get());
        const bool moved = ui::demo_state(demo, sp, lv_tick_get());
        ui::ui_sp(sp);
        if (moved) ui::ui_sp_lyrics(demo.songs[demo.track]);   // next/prev changed the song
        return;
    }
    net::command(cmd.c_str(), ms);
}

ui::SetupView setupView(const net::Status &s) {
    ui::SetupView v;
    switch (s.phase) {
        case net::Phase::Starting: v.kind = ui::SetupView::Starting; break;
        case net::Phase::Joining: v.kind = ui::SetupView::Joining; break;
        case net::Phase::Hotspot: v.kind = ui::SetupView::Hotspot; break;
        case net::Phase::NeedClientId:
        case net::Phase::NeedLogin: v.kind = ui::SetupView::Login; break;
        case net::Phase::Online: v.kind = ui::SetupView::Settings; break;
    }
    v.ssid = s.ssid, v.ip = s.ip, v.ap = s.ap, v.ap_pass = s.ap_pass;
    v.has_client_id = s.phase != net::Phase::NeedClientId;
    v.logged_in = s.phase == net::Phase::Online && !s.demo;
    v.demo = s.demo;
    if (s.note_ms && millis() - s.note_ms < 60000) v.note = s.note;
    return v;
}

void build() {
    lv_obj_t *scr = lv_screen_active();
    ui::ui_sp_open_lyrics(false);
    lv_obj_clean(scr);
    ui::SpHooks hooks;
    hooks.cmd = command;
    hooks.settings = [] { settingsOpen = true, wantBuild = true; };
    ui::sp_attach(scr, hooks);
    const bool player = shown.phase == net::Phase::Online && !settingsOpen;
    if (player) {
        ui::sp_page(scr, 0, 0, display::W, display::H, 0, sp, false);
        ui::ui_sp(sp);
        screen = Screen::Player;
    } else {
        ui::SetupHooks sh;
        sh.demo = [](bool on) { setDemo(on); };
        sh.back = [] { settingsOpen = false, wantBuild = true; };
        ui::setup_page(scr, setupView(shown), sh);
        screen = Screen::Setup;
    }
    built = true;
}

void setDemo(bool on) {
    net::set_demo(on);   // the network task stops (or starts) asking Spotify; the status says so next
    settingsOpen = false, wantBuild = true;
}

// The network task's status changed: rebuild when it changes what the screen shows.
void onStatus(const net::Status &s) {
    const bool rebuild = !built || s.phase != shown.phase || s.demo != shown.demo || strcmp(s.ip, shown.ip) != 0 ||
                         strcmp(s.ssid, shown.ssid) != 0 || strcmp(s.ap, shown.ap) != 0 ||
                         (screen == Screen::Setup && s.note_ms != shown.note_ms);
    if (s.demo != demoOn) {
        demoOn = s.demo;
        if (demoOn) {
            ui::demo_start(demo, lv_tick_get());
            (void)ui::demo_state(demo, sp, lv_tick_get());   // lyrics sent just below either way
            ui::ui_sp_lyrics(demo.songs[demo.track]);
        } else {
            sp = ui::SpState();   // until Spotify's answer comes
        }
    }
    shown = s;
    if (rebuild) build();
}

void onMessage(net::Msg &m) {
    if (demoOn) return;   // stale answers from before the demo
    const uint32_t now = lv_tick_get();
    if (m.kind == net::Msg::Art) {
        Cover c;
        c.id = m.id;
        const char *err = "";
        if (decodeCover((const uint8_t *)m.data.data(), m.data.size(), c, err)) {
            artNext = c;
            pickCover();
            ui::ui_sp(sp);
        } else {
            logf("ui: cover %08lx not shown: %s", (unsigned long)m.id, err);
        }
    } else if (m.kind == net::Msg::Sp) {
        if (ui::apply_sp(sp, m.data.data(), m.data.size(), now)) {
            pickCover();
            ui::ui_sp(sp);
        }
    } else if (m.kind == net::Msg::Lyr) {
        ui::Song song;
        if (ui::parse_lyr(m.data.data(), m.data.size(), song)) ui::ui_sp_lyrics(song);
        else logf("ui: lyrics message not understood (%u bytes)", (unsigned)m.data.size());
    }
}

// --- Console ------------------------------------------------------------------------------------

void shot() {
    // Raw little-endian RGB565, landscape, after a header line; tools/shot.sh reads exactly that many bytes.
    static uint16_t row[display::W];
    char head[48];
    const int n = snprintf(head, sizeof head, "\nSHOT-BEGIN %d %d\n", display::W, display::H);
    console::write((const uint8_t *)head, n);
    for (int y = 0; display::readRow(y, row); y++) console::write((const uint8_t *)row, sizeof row);
    console::write((const uint8_t *)"\nSHOT-END\n", 10);
}

void help() {
    logf("commands: status | shot | tap <x> <y> | swipe <x0> <y0> <x1> <y1> [ms] | lyrics on|off | style <0-6|auto> |"
         " demo on|off | settings | wifi <ssid> <password> | clientid <id> | logout | hotspot | forget |"
         " pretend <artist>|<title>|<album>|<ms>|<cover url> (or off)");
}

void run(const String &line) {
    const String c = line;
    int a, b, x, y, ms = 300;
    if (c == "help") help();
    else if (c == "status") {
        net::print_status();
        const display::Window w = display::takeWindow();
        logf("ui: screen %s, demo %s, %s \"%s\" %ld/%ld ms, cover %08lx, lyrics %s; %lu frames, %.1f ms avg, %.1f ms max; region %u/%u KB free",
             screen == Screen::Player ? "player" : "setup", demoOn ? "on" : "off", sp.ok ? (sp.playing ? "playing" : "paused") : "idle",
             sp.title.c_str(), (long)sp.position(lv_tick_get()), (long)sp.dur, (unsigned long)sp.cover_id, ui::ui_sp_lyrics_open() ? "open" : "closed",
             (unsigned long)w.frames, w.frames ? w.frame_us / 1000.0 / w.frames : 0.0, w.frame_max_us / 1000.0,
             (unsigned)(ui::big_free_bytes() >> 10), (unsigned)(ui::big_capacity() >> 10));
    } else if (c == "shot") shot();
    else if (sscanf(c.c_str(), "tap %d %d", &x, &y) == 2) display::inject(x, y, x, y, 80);
    else if (sscanf(c.c_str(), "swipe %d %d %d %d %d", &a, &b, &x, &y, &ms) >= 4) display::inject(a, b, x, y, ms);
    else if (c == "lyrics on" || c == "lyrics off") ui::ui_sp_open_lyrics(c == "lyrics on");
    else if (c == "style auto") ui::ui_sp_style(-1);
    else if (sscanf(c.c_str(), "style %d", &a) == 1) ui::ui_sp_style(a);
    else if (c == "demo on" || c == "demo off") setDemo(c == "demo on");
    else if (c == "settings") { settingsOpen = true; build(); }
    else if (c.startsWith("wifi ")) {
        const String rest = c.substring(5);
        const int sp1 = rest.indexOf(' ');
        net::set_wifi((sp1 < 0 ? rest : rest.substring(0, sp1)).c_str(), sp1 < 0 ? "" : rest.substring(sp1 + 1).c_str());
        logf("wifi: saved, joining");
    } else if (c.startsWith("clientid ")) net::set_client_id(c.substring(9).c_str()), logf("spotify: client id saved");
    else if (c == "logout") net::logout();
    else if (c == "hotspot") net::open_hotspot();
    else if (c.startsWith("pretend ")) net::pretend(c.substring(8).c_str());
    else if (c == "forget") net::forget_all();
    else logf("unknown command '%s' (help)", c.c_str());
}

// --- UI task ------------------------------------------------------------------------------------

void uiTask(void *) {
    display::begin();
    logf("ui: %s", display::note());
    for (;;) {
        net::Status s;
        net::status(s);
        if (!built || s.version != shown.version) onStatus(s);
        if (wantBuild) wantBuild = false, build();
        while (net::Msg *m = net::take()) {
            onMessage(*m);
            delete m;
        }
        const uint32_t now = lv_tick_get();
        if (demoOn && ui::demo_state(demo, sp, now)) {   // the demo moved on to its next song
            ui::ui_sp(sp);
            ui::ui_sp_lyrics(demo.songs[demo.track]);
        }
        // Once per frame, not once per pass: a lyrics scene costs real time to build.
        static uint32_t lastTick = 0;
        if (now - lastTick >= 8) lastTick = now, ui::ui_sp_tick(now);
        String line;
        while (console::readLine(line)) run(line);
        lv_timer_handler();
        vTaskDelay(1);
    }
}

void nullPutc(char) {}

}  // namespace

void setup() {
    // LVGL's objects and tiny_ttf's caches are thousands of small mallocs; below 4096 bytes they would
    // all land in internal RAM, which Wi-Fi needs. Everything above 256 bytes goes to PSRAM.
    heap_caps_malloc_extmem_enable(256);
    console::begin();
    auto cfg = M5.config();
    cfg.serial_baudrate = 0;   // the USB-Serial-JTAG belongs to the console
    M5.begin(cfg);
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_rom_install_channel_putc(1, nullPutc);   // ROM printf would land in the middle of a screenshot
    esp_rom_install_channel_putc(2, nullPutc);
    logf("boot: Tab5 Spotify, reset reason %d", (int)esp_reset_reason());
    // The lyrics' region, while PSRAM is still in one piece.
    void *r = heap_caps_aligned_alloc(128, kLyricsRegion, MALLOC_CAP_SPIRAM);
    if (!r || !ui::big_init(r, kLyricsRegion)) {
        if (r) heap_caps_free(r);
        logf("boot: no lyrics region: the lyrics' masks use the general heap");
    }
    net::prepare();
    xTaskCreatePinnedToCore(uiTask, "ui", 20 * 1024, nullptr, 2, nullptr, 1);
    delay(300);      // the draw buffer takes its internal RAM first
    net::begin();    // then esp_hosted's threads (they fail below ~45 KB free)
    help();
}

void loop() { vTaskDelete(nullptr); }
