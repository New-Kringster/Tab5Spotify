// The Spotify page and its full-screen lyrics (spotify_ui.h). Deliberately quieter than the rest
// of the D3 Arcade deck: one card tinted by the cover, white type, a thin bar, a round play button.
#include "nowplaying.h"
#include "cjk.h"
#include "icons.h"
#include <algorithm>
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstring>

extern "C" {
#define FONT(n) extern const unsigned char font_##n[]; extern const size_t font_##n##_size;
FONT(ly_figtree_800) FONT(inter_600) FONT(lucide)
#undef FONT
}

namespace ui {

namespace {

const lv_font_t *font(const unsigned char *d, size_t n, int px) {
    return with_cjk(lv_tiny_ttf_create_data_ex(d, n, px, LV_FONT_KERNING_NORMAL, 64), px);
}
struct Fonts {
    const lv_font_t *title, *line, *body, *small, *icon_big, *icon, *icon_small;
};
const Fonts &fonts() {
    static Fonts f = {
        font(font_ly_figtree_800, font_ly_figtree_800_size, 56),
        font(font_ly_figtree_800, font_ly_figtree_800_size, 28),
        font(font_inter_600, font_inter_600_size, 27),
        font(font_inter_600, font_inter_600_size, 19),
        font(font_lucide, font_lucide_size, 40),
        font(font_lucide, font_lucide_size, 34),
        font(font_lucide, font_lucide_size, 26),
    };
    return f;
}

std::string icon(const char *name) {
    int lo = 0, hi = (int)ui_icon_count - 1;
    uint32_t cp = 0x3F;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(ui_icons[mid].name, name);
        if (!c) { cp = ui_icons[mid].cp; break; }
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    char b[5] = {};
    if (cp < 0x80) b[0] = (char)cp;
    else if (cp < 0x800) b[0] = (char)(0xC0 | cp >> 6), b[1] = (char)(0x80 | (cp & 0x3F));
    else if (cp < 0x10000) b[0] = (char)(0xE0 | cp >> 12), b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F));
    else b[0] = (char)(0xF0 | cp >> 18), b[1] = (char)(0x80 | ((cp >> 12) & 0x3F)), b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)), b[3] = (char)(0x80 | (cp & 0x3F));
    return b;
}

lv_obj_t *plain(lv_obj_t *p) {
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
lv_obj_t *label(lv_obj_t *p, const std::string &s, const lv_font_t *f, lv_color_t c, lv_opa_t opa = LV_OPA_COVER) {
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, s.c_str());
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    return l;
}
void set_text(lv_obj_t *l, const std::string &s) {
    if (l && strcmp(lv_label_get_text(l), s.c_str())) lv_label_set_text(l, s.c_str());
}
// The small line over the title, and the title and the line under it when nothing plays. The
// network side says why nothing plays in err ("Not logged in", "Nothing playing", ...) and what to
// do about it in hint.
std::string sub_line(const SpState &s) {
    if (!s.known) return "Connecting";
    if (!s.ok) return "Spotify";
    if (!s.device.empty()) return std::string(s.playing ? "Playing on " : "Paused on ") + s.device;
    return s.playing ? "Now playing" : "Paused";
}
std::string idle_title(const SpState &s) { return s.err.empty() ? std::string("Nothing playing") : s.err; }
std::string hint_line(const SpState &s) { return s.hint.empty() ? std::string("Play something on Spotify") : s.hint; }
std::string clock(int32_t ms) {
    char b[16];
    int s = std::max(0, (int)(ms / 1000));
    snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
    return b;
}
lv_color_t card_top(uint32_t c) {
    lv_color_t col = lv_color_hex(c);
    // Spotify tints the player with the cover's colour, darkened; greys stay grey.
    uint8_t mx = std::max({col.red, col.green, col.blue}), mn = std::min({col.red, col.green, col.blue});
    if (mx - mn < 30) return lv_color_hex(0x404040);
    // ...and dark enough that the white title on it reads (a yellow cover at 150 is only 3.8:1).
    for (float k = 150.f / std::max<uint8_t>(1, mx);; k *= 0.94f) {
        lv_color_t t = lv_color_make((uint8_t)std::min(255.f, col.red * k), (uint8_t)std::min(255.f, col.green * k), (uint8_t)std::min(255.f, col.blue * k));
        if (ly_contrast(t, lv_color_white()) >= 4.5f || k < 0.2f) return t;
    }
}

struct {
    lv_obj_t *scr = nullptr;
    SpHooks hooks;
    // the live page (null while not built, or after ui_build cleared the screen)
    lv_obj_t *card = nullptr, *cover = nullptr, *cover_ph = nullptr, *title = nullptr, *artist = nullptr, *sub = nullptr;
    lv_obj_t *fill = nullptr, *t_pos = nullptr, *t_dur = nullptr, *play = nullptr, *line = nullptr, *next_line = nullptr;
    int bar_w = 0, cover_size = 0, shown_fill = -1, shown_sec = -1, shown_line = -2;
    std::shared_ptr<const std::vector<uint16_t>> cover_hold;
    lv_image_dsc_t cover_dsc{};
    uint32_t cover_shown = 0;
    // lyrics
    Song song;
    std::string track;     // the track the page shows
    int style = -1;        // forced style for this track, -1: ly_style_for
    lv_obj_t *overlay = nullptr, *ly = nullptr, *chip = nullptr, *chip_l = nullptr;
    std::vector<lv_obj_t *> hid;   // the screen's other children, hidden while the overlay covers them
    bool sim = false; int32_t sim_pos = 0; uint32_t sim_t0 = 0;   // debug: lyrics on a local clock
    int fixture = 0; Song fx;                                       // debug: a made-up song, the same every run (measuring); 1, 2: which
    uint32_t chip_until = 0;
    SpState st;            // the last state shown
} sp;

LyStyle style_now() { return sp.style >= 0 ? (LyStyle)sp.style : ly_style_for(sp.track); }

void cmd(const char *c, int ms = 0) {
    if (sp.hooks.cmd) sp.hooks.cmd(c, ms);
}

const Song &song_for_track() {
    if (sp.fixture) return sp.fx;
    static Song loading;
    loading.state = "loading";
    if (sp.song.id == sp.track && !sp.track.empty()) return sp.song;
    loading.id = sp.track;
    return loading;
}

void set_cover(const SpState &s) {
    if (!sp.cover) return;
    const bool have = s.cover && s.cover_w > 0;
    if (have && s.cover_id != sp.cover_shown) {
        sp.cover_hold = s.cover;
        sp.cover_dsc = {};
        sp.cover_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        sp.cover_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        sp.cover_dsc.header.w = (uint32_t)s.cover_w;
        sp.cover_dsc.header.h = (uint32_t)s.cover_h;
        sp.cover_dsc.header.stride = (uint32_t)s.cover_w * 2;
        sp.cover_dsc.data = (const uint8_t *)sp.cover_hold->data();
        sp.cover_dsc.data_size = (uint32_t)sp.cover_hold->size() * 2;
        lv_image_set_src(sp.cover, &sp.cover_dsc);
        lv_image_set_scale(sp.cover, (uint32_t)(sp.cover_size * 256 / s.cover_w));
        sp.cover_shown = s.cover_id;
    }
    if (have) lv_obj_remove_flag(sp.cover, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(sp.cover, LV_OBJ_FLAG_HIDDEN);
}

void chip_show(uint32_t now) {
    if (!sp.chip) return;
    char b[48];
    snprintf(b, sizeof b, "%s", ly_style_name(style_now()));
    lv_label_set_text(sp.chip_l, b);
    lv_obj_remove_flag(sp.chip, LV_OBJ_FLAG_HIDDEN);
    sp.chip_until = now + 2200;
}

}  // namespace

void sp_attach(lv_obj_t *scr, const SpHooks &hooks) {
    sp.scr = scr;
    sp.hooks = hooks;
    sp.card = sp.cover = sp.cover_ph = sp.title = sp.artist = sp.sub = nullptr;
    sp.fill = sp.t_pos = sp.t_dur = sp.play = sp.line = sp.next_line = nullptr;
    sp.overlay = sp.ly = sp.chip = sp.chip_l = nullptr;   // lv_obj_clean took them
    sp.hid.clear();
    sp.cover_shown = 0;
    sp.shown_fill = sp.shown_sec = -1;
    sp.shown_line = -2;
}

void sp_page(lv_obj_t *parent, int x, int y, int w, int h, int radius, const SpState &s, bool snapshot) {
    const Fonts &F = fonts();
    const lv_color_t white = lv_color_white();
    lv_obj_t *card = plain(parent);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, w, h);
    lv_obj_set_style_radius(card, radius, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(card, card_top(s.colour), 0);
    lv_obj_set_style_bg_grad_color(card, lv_color_hex(0x121212), 0);
    lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_main_stop(card, 0, 0);
    lv_obj_set_style_bg_grad_stop(card, 255, 0);

    const int pad = h >= 700 ? 60 : 44, cs = std::min(h - 2 * pad, 600);
    lv_obj_t *ph = plain(card);   // the cover's place: a dark square with a note until the art comes
    lv_obj_set_pos(ph, pad, (h - cs) / 2);
    lv_obj_set_size(ph, cs, cs);
    lv_obj_set_style_radius(ph, 12, 0);
    lv_obj_set_style_bg_opa(ph, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(ph, lv_color_hex(0x282828), 0);
    lv_obj_set_style_shadow_width(ph, 48, 0);
    lv_obj_set_style_shadow_color(ph, lv_color_black(), 0);
    lv_obj_set_style_shadow_opa(ph, LV_OPA_40, 0);
    lv_obj_set_style_shadow_offset_y(ph, 16, 0);
    lv_obj_t *note = label(ph, icon("music"), F.icon_big, lv_color_hex(0x7A7A7A));
    lv_obj_center(note);
    lv_obj_t *cov = lv_image_create(ph);
    lv_obj_set_size(cov, cs, cs);
    lv_obj_set_pos(cov, 0, 0);
    lv_image_set_inner_align(cov, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_antialias(cov, true);
    lv_obj_set_style_radius(cov, 12, 0);
    lv_obj_set_style_clip_corner(cov, true, 0);
    lv_obj_add_flag(cov, LV_OBJ_FLAG_HIDDEN);

    // The right column: what's playing at the top, the line being sung, then the transport.
    const int cx = pad + cs + 64, cw = w - cx - pad;
    lv_obj_t *col = plain(card);
    lv_obj_set_pos(col, cx, (h - cs) / 2);
    lv_obj_set_size(col, cw, cs);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);

    std::string sub = sub_line(s);
    lv_obj_t *subl = label(col, sub, F.small, white, LV_OPA_70);
    lv_obj_set_style_pad_bottom(subl, 10, 0);
    lv_obj_t *title = label(col, s.ok ? s.title : idle_title(s), F.title, white);
    lv_obj_set_width(title, cw);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_height(title, 2 * lv_font_get_line_height(F.title), 0);
    lv_obj_t *artist = label(col, s.ok ? s.artist : hint_line(s), F.body, white, LV_OPA_70);
    lv_obj_set_width(artist, cw);
    lv_label_set_long_mode(artist, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_pad_top(artist, 8, 0);

    lv_obj_t *grow = plain(col);
    lv_obj_set_flex_grow(grow, 1);
    lv_obj_set_width(grow, cw);

    // The lyric being sung, and the next one, dimmer. A tap opens the lyrics.
    lv_obj_t *lyr = plain(col);
    lv_obj_set_size(lyr, cw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(lyr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_bottom(lyr, 26, 0);
    lv_obj_t *line = label(lyr, "", F.line, white);
    lv_obj_set_width(line, cw);
    lv_label_set_long_mode(line, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(line, lv_font_get_line_height(F.line));
    lv_obj_t *next_line = label(lyr, "", F.line, white, LV_OPA_40);
    lv_obj_set_width(next_line, cw);
    lv_label_set_long_mode(next_line, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(next_line, lv_font_get_line_height(F.line));

    // Progress.
    lv_obj_t *track = plain(col);
    lv_obj_set_size(track, cw, 6);
    lv_obj_set_style_radius(track, 3, 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_30, 0);
    lv_obj_set_style_bg_color(track, white, 0);
    lv_obj_t *fill = plain(track);
    lv_obj_set_style_radius(fill, 3, 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(fill, white, 0);
    const int32_t pos = s.position(lv_tick_get());
    lv_obj_set_size(fill, s.dur > 0 ? std::clamp((int)((int64_t)cw * pos / s.dur), 6, cw) : 0, 6);
    lv_obj_t *times = plain(col);
    lv_obj_set_size(times, cw, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(times, 10, 0);
    lv_obj_t *tp = label(times, s.ok ? clock(pos) : "", F.small, white, LV_OPA_70);
    lv_obj_t *td = label(times, s.ok ? clock(s.dur) : "", F.small, white, LV_OPA_70);
    lv_obj_align(td, LV_ALIGN_TOP_RIGHT, 0, 0);

    // Transport: previous, a round white play/pause, next; lyrics at the far end.
    lv_obj_t *row = plain(col);
    lv_obj_set_size(row, cw, 96);
    lv_obj_set_style_pad_top(row, 14, 0);
    auto ctl = [&](const char *ic, const lv_font_t *f, int size, bool round) {
        lv_obj_t *b = plain(row);
        lv_obj_set_size(b, size, size);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        if (round) {
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(b, white, 0);
            lv_obj_set_style_transform_scale(b, 240, LV_STATE_PRESSED);
        } else {
            lv_obj_set_style_bg_opa(b, LV_OPA_20, LV_STATE_PRESSED);
            lv_obj_set_style_bg_color(b, white, LV_STATE_PRESSED);
        }
        lv_obj_t *l = label(b, icon(ic), f, round ? lv_color_black() : white);
        lv_obj_center(l);
        return std::make_pair(b, l);
    };
    auto prev = ctl("skip-back", F.icon, 72, false);
    lv_obj_align(prev.first, LV_ALIGN_LEFT_MID, -12, 0);
    auto play = ctl(s.playing ? "pause" : "play", F.icon, 84, true);
    lv_obj_align(play.first, LV_ALIGN_LEFT_MID, 78, 0);
    if (!s.playing) lv_obj_set_style_translate_x(play.second, 3, 0);   // a play triangle looks centred a little right
    auto next = ctl("skip-forward", F.icon, 72, false);
    lv_obj_align(next.first, LV_ALIGN_LEFT_MID, 180, 0);
    lv_obj_t *lb = plain(row);
    lv_obj_set_size(lb, LV_SIZE_CONTENT, 52);
    lv_obj_set_style_pad_hor(lb, 22, 0);
    lv_obj_set_style_radius(lb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(lb, LV_OPA_20, 0);
    lv_obj_set_style_bg_opa(lb, LV_OPA_40, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(lb, white, 0);
    lv_obj_add_flag(lb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(lb, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(lb, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(lb, 10, 0);
    label(lb, icon("mic-vocal"), F.icon_small, white);
    label(lb, "Lyrics", F.small, white);
    lv_obj_align(lb, LV_ALIGN_RIGHT_MID, 0, 0);

    // Settings: a quiet gear in the top right corner, over the card.
    lv_obj_t *gear = plain(card);
    lv_obj_set_size(gear, 60, 60);
    lv_obj_set_pos(gear, w - 60 - 14, 14);
    lv_obj_set_style_radius(gear, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(gear, white, 0);
    lv_obj_set_style_bg_opa(gear, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_add_flag(gear, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(label(gear, icon("settings"), F.icon_small, white, LV_OPA_50));
#if TAB5_DUMMY
    lv_obj_add_flag(gear, LV_OBJ_FLAG_HIDDEN);   // the dummy has no setup to open
#endif

    if (snapshot) {   // a swipe picture: the cover as it is now, nothing live
        if (s.cover && s.cover_w > 0) {
            static lv_image_dsc_t snap_dsc;
            snap_dsc = {};
            snap_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
            snap_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
            snap_dsc.header.w = (uint32_t)s.cover_w, snap_dsc.header.h = (uint32_t)s.cover_h;
            snap_dsc.header.stride = (uint32_t)s.cover_w * 2;
            snap_dsc.data = (const uint8_t *)s.cover->data();
            snap_dsc.data_size = (uint32_t)s.cover->size() * 2;
            lv_image_set_src(cov, &snap_dsc);
            lv_image_set_scale(cov, (uint32_t)(cs * 256 / s.cover_w));
            lv_obj_remove_flag(cov, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (sp.card) return;   // a second Spotify page stays a picture: the first one is live
    sp.cover_size = cs;
    sp.card = card, sp.cover = cov, sp.cover_ph = ph, sp.title = title, sp.artist = artist, sp.sub = subl;
    sp.fill = fill, sp.t_pos = tp, sp.t_dur = td, sp.play = play.second, sp.line = line, sp.next_line = next_line;
    sp.bar_w = cw;
    sp.shown_fill = sp.shown_sec = -1, sp.shown_line = -2;
    sp.cover_shown = 0;
    sp.st = s;
    set_cover(s);
    lv_obj_add_event_cb(prev.first, [](lv_event_t *) { cmd("prev"); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(next.first, [](lv_event_t *) { cmd("next"); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(play.first, [](lv_event_t *) {
        // Show the change at once; Spotify's next answer confirms it.
        sp.st.pos = sp.st.position(lv_tick_get()), sp.st.pos_at = lv_tick_get(), sp.st.playing = !sp.st.playing;
        if (sp.play) {
            set_text(sp.play, icon(sp.st.playing ? "pause" : "play"));
            lv_obj_set_style_translate_x(sp.play, sp.st.playing ? 0 : 3, 0);
        }
        cmd("playpause");
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(lb, [](lv_event_t *) { ui_sp_open_lyrics(true); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(gear, [](lv_event_t *) { if (sp.hooks.settings) sp.hooks.settings(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(lyr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lyr, [](lv_event_t *) { ui_sp_open_lyrics(true); }, LV_EVENT_CLICKED, nullptr);
    // Seek by tapping the bar (a generous strip round it).
    lv_obj_add_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(track, 24);
    lv_obj_add_event_cb(track, [](lv_event_t *e) {
        lv_obj_t *t = lv_event_get_target_obj(e);
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        lv_area_t a;
        lv_obj_get_coords(t, &a);
        if (sp.st.dur <= 0) return;
        int ms = (int)((int64_t)std::clamp((int)(p.x - a.x1), 0, (int)lv_area_get_width(&a)) * sp.st.dur / lv_area_get_width(&a));
        sp.st.pos = ms, sp.st.pos_at = lv_tick_get();
        cmd("seek", ms);
    }, LV_EVENT_CLICKED, nullptr);
}

void ui_sp(const SpState &s) {
    const bool new_track = s.id != sp.track;
    sp.track = s.id;
    if (new_track && !sp.fixture) sp.style = -1;
    sp.st = s;
    if (sp.card) {
        set_text(sp.sub, sub_line(s));
        set_text(sp.title, s.ok ? s.title : idle_title(s));
        set_text(sp.artist, s.ok ? s.artist : hint_line(s));
        set_text(sp.play, icon(s.playing ? "pause" : "play"));
        lv_obj_set_style_translate_x(sp.play, s.playing ? 0 : 3, 0);
        set_text(sp.t_dur, s.ok ? clock(s.dur) : "");
        lv_obj_set_style_bg_color(sp.card, card_top(s.colour), 0);
        set_cover(s);
        sp.shown_sec = -1, sp.shown_line = -2;
    }
    if (sp.ly && new_track) {
        lyrics_set(sp.ly, song_for_track(), style_now(), lv_color_hex(s.colour));
        chip_show(lv_tick_get());
    } else if (sp.ly) {
        lyrics_set_cover(sp.ly, lv_color_hex(s.colour));
    }
}

void ui_sp_lyrics(const Song &song) {
    sp.song = song;
    sp.song.dur = sp.st.dur;
    sp.shown_line = -2;
    if (sp.ly && song.id == sp.track && !sp.fixture) lyrics_set(sp.ly, sp.song, style_now(), lv_color_hex(sp.st.colour));
}

bool ui_sp_lyrics_open() { return sp.overlay != nullptr; }

void ui_sp_open_lyrics(bool open) {
    if (!open) {
        if (sp.overlay) lv_obj_delete(sp.overlay);
        if (sp.ly) ly_release();   // the lyrics' masks (up to 9 MB): the swipe snapshots want it back
        sp.overlay = sp.ly = sp.chip = sp.chip_l = nullptr;
        for (lv_obj_t *o : sp.hid) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        sp.hid.clear();
        return;
    }
    if (sp.overlay || !sp.scr) return;
    const Fonts &F = fonts();
    sp.overlay = plain(sp.scr);
    lv_obj_set_size(sp.overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(sp.overlay, LV_OBJ_FLAG_CLICKABLE);
    sp.ly = lyrics_create(sp.overlay);
    lyrics_set(sp.ly, song_for_track(), style_now(), lv_color_hex(sp.st.colour));
    lv_obj_add_event_cb(sp.ly, [](lv_event_t *) {   // a tap: the next style
        sp.style = ((int)style_now() + 1) % LY_STYLES;
        lyrics_set_style(sp.ly, (LyStyle)sp.style);
        chip_show(lv_tick_get());
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *close = plain(sp.overlay);
    lv_obj_set_size(close, 64, 64);
    lv_obj_set_pos(close, 24, 24);
    lv_obj_set_style_radius(close, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(close, LV_OPA_30, 0);
    lv_obj_set_style_bg_opa(close, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(close, lv_color_black(), 0);
    lv_obj_add_flag(close, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(close, 16);
    lv_obj_t *cl = label(close, icon("chevron-down"), F.icon, lv_color_white());
    lv_obj_center(cl);
    lv_obj_add_event_cb(close, [](lv_event_t *) { ui_sp_open_lyrics(false); }, LV_EVENT_CLICKED, nullptr);
    sp.chip = plain(sp.overlay);
    lv_obj_set_size(sp.chip, LV_SIZE_CONTENT, 44);
    lv_obj_set_style_pad_hor(sp.chip, 20, 0);
    lv_obj_set_style_radius(sp.chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(sp.chip, LV_OPA_40, 0);
    lv_obj_set_style_bg_color(sp.chip, lv_color_black(), 0);
    lv_obj_align(sp.chip, LV_ALIGN_BOTTOM_RIGHT, -24, -24);
    sp.chip_l = label(sp.chip, "", F.small, lv_color_white());
    lv_obj_center(sp.chip_l);
    chip_show(lv_tick_get());
    lv_obj_move_foreground(sp.overlay);
    // Everything under the overlay is hidden while it is open: their updates (the card's progress,
    // the status bar) would otherwise cost lyric frames, redrawn under a screen that covers them.
    for (uint32_t i = 0; i < lv_obj_get_child_count(sp.scr); i++) {
        lv_obj_t *c = lv_obj_get_child(sp.scr, (int32_t)i);
        if (c == sp.overlay || lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
        sp.hid.push_back(c);
    }
}

void ui_sp_style(int style) {
    sp.style = style;
    if (sp.ly) lyrics_set_style(sp.ly, style_now()), chip_show(lv_tick_get());
}

LyStats ui_sp_stats() { return sp.ly ? lyrics_stats(sp.ly) : LyStats{}; }
int ui_sp_style_now() { return (int)style_now(); }
// Made-up songs for measuring, timed like real ones and the same every run (whatever is playing).
// 1: filler words, lines of 3 to 9 words, quick runs, held words and instrumental gaps.
Song fixture_latin() {
    static const char *words[] = {"light", "golden", "midnight", "we", "run", "through", "the", "city", "never", "again", "hold", "on",
                                  "summer", "falling", "slowly", "electric", "you", "and", "I", "dancing", "under", "neon", "skies",
                                  "remember", "way", "it", "felt", "forever", "young", "wild", "heart", "fire", "ocean", "waves",
                                  "breaking", "silence", "echo", "tonight", "stars", "burning", "bright", "carry", "me", "home", "lost",
                                  "found", "running", "out", "of", "time", "oh", "yeah", "beautiful", "everything", "nothing", "somewhere",
                                  "between", "don't", "let", "go"};
    const int nw = (int)(sizeof words / sizeof *words);
    uint32_t r = 12345;
    auto rnd = [&](uint32_t n) { r = r * 1664525u + 1013904223u; return (r >> 8) % n; };
    Song f;
    f.id = "fixture", f.state = "synced", f.word_sync = true;
    int32_t t = 3000;
    for (int li = 0; li < 70; li++) {
        LyLine l;
        l.ms = t;
        const int n = 3 + (int)rnd(7);
        for (int k = 0; k < n; k++) {
            LyWord w;
            w.text = words[rnd(nw)], w.ms = t;
            if (!l.text.empty()) l.text += ' ';
            l.text += w.text;
            l.words.push_back(w);
            t += rnd(100) < 15 ? 700 + (int32_t)rnd(700) : 150 + (int32_t)rnd(350);   // some words held
        }
        l.end = t;
        f.lines.push_back(l);
        t += li % 10 == 9 ? 6000 : 300 + (int32_t)rnd(1200);   // now and then an instrumental gap
    }
    f.dur = t + 5000;
    return f;
}

// 2: Korean (spaced words), Japanese (unspaced phrases, a whole line as one word now and then),
// English, the background singers in brackets after a word, and echo lines all in brackets that
// start before the line they answer ends (lyrics.cpp: prepare).
Song fixture_cjk() {
    static const char *ko[] = {"사랑해", "너의", "목소리", "하늘", "별빛", "아래", "우리", "다시", "만나", "기억해", "밤새", "춤을", "춰",
                               "꿈속에서", "너를", "불러", "괜찮아", "오늘", "밤", "영원히", "빠져버리는", "말해줄래?"};
    static const char *ja[] = {"夢ならば", "あなたの声が", "聞こえる", "夜空に", "消えてく", "光の中で", "忘れないで", "ずっと", "二人の",
                               "思い出", "走り出した", "未来へ", "心が", "震えてる", "今夜", "星屑の", "雨上がりの", "街を抜けて"};
    static const char *en[] = {"baby", "you", "got", "me", "feeling", "so", "crazy", "tonight", "hold", "on", "never", "let", "go", "daydream"};
    static const char *bg[] = {"(oh)", "(yeah)", "(baby)", "(ooh)", "(다시)", "(ずっと)", "(hey)", "(crazy)"};
    uint32_t r = 54321;
    auto rnd = [&](uint32_t n) { r = r * 1664525u + 1013904223u; return (r >> 8) % n; };
    auto chars = [](const char *s) { int n = 0; for (; *s; s++) n += ((uint8_t)*s & 0xC0) != 0x80; return n; };
    Song f;
    f.id = "fixture2", f.state = "synced", f.word_sync = true;
    int32_t t = 3000;
    for (int li = 0; li < 60; li++) {
        LyLine l;
        l.ms = t;
        auto add = [&](const std::string &w, int32_t dur) {
            if (!l.text.empty()) l.text += ' ';
            l.text += w;
            l.words.push_back({w, t});
            t += dur;
        };
        const int kind = li % 5;   // Korean, Japanese, English with echoes, mixed, Japanese as one word
        if (kind == 0 || kind == 3) {
            const int n = 3 + (int)rnd(4);
            for (int k = 0; k < n; k++) {
                const bool eng = kind == 3 && rnd(3) == 0;
                add(eng ? en[rnd(14)] : ko[rnd(22)], rnd(100) < 15 ? 700 + (int32_t)rnd(600) : 220 + (int32_t)rnd(300));
                if (rnd(100) < 25) add(bg[rnd(8)], 250 + (int32_t)rnd(250));   // answered by the background singers
            }
        } else if (kind == 1) {
            const int n = 2 + (int)rnd(2);
            for (int k = 0; k < n; k++) {
                const char *p = ja[rnd(18)];
                add(p, chars(p) * (150 + (int32_t)rnd(80)));
            }
            if (rnd(2)) add(bg[5], 500);
        } else if (kind == 4) {
            std::string p;
            for (int k = 0; k < 3; k++) p += ja[rnd(18)];
            add(p, chars(p.c_str()) * 170);
        } else {
            const int n = 3 + (int)rnd(4);
            for (int k = 0; k < n; k++) add(en[rnd(14)], 200 + (int32_t)rnd(300));
        }
        l.end = t;
        f.lines.push_back(l);
        // English lines: an echo of their last two words, all in brackets, from before they end.
        if (kind == 2) {
            LyLine e;
            e.ms = t - 400;
            int32_t u = e.ms;
            for (size_t k = l.words.size() - 2; k < l.words.size(); k++) {
                const std::string w = (k + 2 == l.words.size() ? "(" : "") + l.words[k].text + (k + 1 == l.words.size() ? ")" : "");
                e.text += (e.text.empty() ? "" : " ") + w;
                e.words.push_back({w, u});
                u += 450;
            }
            e.end = u + 300;
            f.lines.push_back(e);
            t = std::max(t, e.ms + 700);
        }
        t += li % 10 == 9 ? 6000 : 300 + (int32_t)rnd(1000);
    }
    f.dur = t + 5000;
    return f;
}

Song ly_fixture(int which) { return which == 2 ? fixture_cjk() : which ? fixture_latin() : Song{}; }

void ui_sp_fixture(int which) {
    if (which != sp.fixture || sp.fx.lines.empty()) sp.fx = ly_fixture(which);
    sp.fixture = which;
    if (sp.ly) lyrics_set(sp.ly, song_for_track(), style_now(), lv_color_hex(sp.st.colour));
}

void ui_sp_sim(int32_t from_ms, uint32_t now) { sp.sim = from_ms >= 0, sp.sim_pos = from_ms, sp.sim_t0 = now; }

void ui_sp_tick(uint32_t now) {
    const SpState &s = sp.st;
    const int32_t pos = sp.sim ? sp.sim_pos + (int32_t)(now - sp.sim_t0) : s.position(now);
    if (sp.card && s.ok) {
        int fw = s.dur > 0 ? std::clamp((int)((int64_t)sp.bar_w * pos / s.dur), 6, sp.bar_w) : 0;
        if (fw != sp.shown_fill) lv_obj_set_width(sp.fill, fw), sp.shown_fill = fw;
        if (pos / 1000 != sp.shown_sec) set_text(sp.t_pos, clock(pos)), sp.shown_sec = pos / 1000;
        int a = -1;
        const Song &song = song_for_track();
        if (song.state == "synced")
            for (int i = 0; i < (int)song.lines.size() && song.lines[i].ms <= pos + 150; i++) a = i;
        if (a != sp.shown_line) {
            sp.shown_line = a;
            auto text_of = [&](int i) { return i >= 0 && i < (int)song.lines.size() ? (song.lines[i].text.empty() ? std::string("...") : song.lines[i].text) : std::string(); };
            set_text(sp.line, song.state == "synced" ? (a < 0 ? text_of(0).empty() ? "" : "..." : text_of(a)) : "");
            set_text(sp.next_line, song.state == "synced" ? text_of(a < 0 ? 0 : a + 1) : "");
        }
    }
    if (sp.ly) {
        lyrics_tick(sp.ly, pos);
        if (sp.chip && sp.chip_until && (int32_t)(now - sp.chip_until) > 0) lv_obj_add_flag(sp.chip, LV_OBJ_FLAG_HIDDEN), sp.chip_until = 0;
    }
}

}  // namespace ui
