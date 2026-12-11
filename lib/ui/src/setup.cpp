#include "setup.h"
#include "cjk.h"
#include "icons.h"
#include <cstring>

#define FONT(n) extern "C" const unsigned char font_##n[]; extern "C" const size_t font_##n##_size;
FONT(ly_figtree_800) FONT(inter_600) FONT(lucide)
#undef FONT

namespace ui {

namespace {

const lv_color_t kGreen = lv_color_hex(0x1ED760);

struct Fonts { const lv_font_t *title, *body, *small, *num; };
const Fonts &fonts() {
    auto f = [](const unsigned char *d, size_t n, int px) { return with_cjk(lv_tiny_ttf_create_data_ex(d, n, px, LV_FONT_KERNING_NORMAL, 64), px); };
    static Fonts F = {
        f(font_ly_figtree_800, font_ly_figtree_800_size, 56),
        f(font_inter_600, font_inter_600_size, 27),
        f(font_inter_600, font_inter_600_size, 21),
        f(font_ly_figtree_800, font_ly_figtree_800_size, 24),
    };
    return F;
}

lv_obj_t *box(lv_obj_t *p) {
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

lv_obj_t *text(lv_obj_t *p, const std::string &s, const lv_font_t *f, lv_color_t c, lv_opa_t opa = LV_OPA_COVER) {
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, s.c_str());
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    return l;
}

// A numbered step: a green disc with the number, the words beside it.
void step(lv_obj_t *col, int n, const std::string &words, int w) {
    const Fonts &F = fonts();
    lv_obj_t *row = box(col);
    lv_obj_set_size(row, w, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_bottom(row, 22, 0);
    lv_obj_t *disc = box(row);
    lv_obj_set_size(disc, 40, 40);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(disc, kGreen, 0);
    lv_obj_t *num = text(disc, std::to_string(n), F.num, lv_color_black());
    lv_obj_center(num);
    lv_obj_t *l = text(row, words, F.body, lv_color_white(), LV_OPA_80);
    lv_obj_set_pos(l, 60, 3);
    lv_obj_set_width(l, w - 60);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_line_space(l, 6, 0);
}

lv_obj_t *button(lv_obj_t *p, const std::string &label, bool primary) {
    lv_obj_t *b = box(p);
    lv_obj_set_size(b, LV_SIZE_CONTENT, 64);
    lv_obj_set_style_pad_hor(b, 34, 0);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, primary ? kGreen : lv_color_hex(0x2A2A2A), 0);
    lv_obj_set_style_bg_color(b, primary ? lv_color_hex(0x169C46) : lv_color_hex(0x3E3E3E), LV_STATE_PRESSED);
    lv_obj_set_style_transform_scale(b, 245, LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *l = text(b, label, fonts().body, primary ? lv_color_black() : lv_color_white());
    lv_obj_center(l);
    return b;
}

struct Hooked { SetupHooks hooks; bool demo; };
Hooked hooked;

}  // namespace

std::string setup_qr(const SetupView &v) {
    if (v.kind == SetupView::Hotspot) return "WIFI:T:WPA;S:" + v.ap + ";P:" + v.ap_pass + ";;";
    if ((v.kind == SetupView::Login || v.kind == SetupView::Settings) && !v.ip.empty()) return "http://" + v.ip + "/";
    return "";
}

void setup_page(lv_obj_t *parent, const SetupView &v, const SetupHooks &hooks) {
    const Fonts &F = fonts();
    hooked = {hooks, v.demo};
    const int W = lv_obj_get_width(parent), H = lv_obj_get_height(parent);
    lv_obj_t *bg = box(parent);
    lv_obj_set_size(bg, W, H);
    lv_obj_set_style_bg_opa(bg, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(bg, lv_color_hex(0x1E3A2A), 0);
    lv_obj_set_style_bg_grad_color(bg, lv_color_hex(0x121212), 0);
    lv_obj_set_style_bg_grad_dir(bg, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_main_stop(bg, 0, 0);
    lv_obj_set_style_bg_grad_stop(bg, 200, 0);

    const std::string qr = setup_qr(v);
    const int pad = 80, qs = 400, cw = qr.empty() ? W - 2 * pad : W - 2 * pad - qs - 100;
    lv_obj_t *col = box(bg);
    lv_obj_set_pos(col, pad, 70);
    lv_obj_set_size(col, cw, H - 70 - 60);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *brand = text(col, "Tab5 Spotify", F.small, kGreen);
    lv_obj_set_style_pad_bottom(brand, 10, 0);
    std::string title;
    switch (v.kind) {
        case SetupView::Starting: title = "Starting"; break;
        case SetupView::Joining: title = "Joining Wi-Fi"; break;
        case SetupView::Hotspot: title = "Connect to Wi-Fi"; break;
        case SetupView::Login: title = v.has_client_id ? "Log in to Spotify" : "Set up Spotify"; break;
        case SetupView::Settings: title = "Settings"; break;
    }
    lv_obj_t *t = text(col, title, F.title, lv_color_white());
    lv_obj_set_style_pad_bottom(t, 34, 0);

    switch (v.kind) {
        case SetupView::Starting:
            text(col, "One moment.", F.body, lv_color_white(), LV_OPA_70);
            break;
        case SetupView::Joining:
            text(col, "Connecting to " + (v.ssid.empty() ? std::string("your network") : v.ssid) + "...", F.body, lv_color_white(), LV_OPA_70);
            break;
        case SetupView::Hotspot:
            step(col, 1, "Scan the code with your phone's camera to join the Tab5's own Wi-Fi.", cw);
            step(col, 2, "A setup page opens. If it doesn't, open http://" + v.ip + "/ in the browser.", cw);
            step(col, 3, "Pick your Wi-Fi network and type its password. The Tab5 joins it and shows the next step.", cw);
            break;
        case SetupView::Login:
            step(col, 1, "On a phone or computer on the same Wi-Fi" + (v.ssid.empty() ? std::string() : " (" + v.ssid + ")") +
                             ", scan the code or open http://" + v.ip + "/",
                 cw);
            step(col, 2, "Make your own Spotify app (free, a minute) and paste its Client ID. The page shows how.", cw);
            step(col, 3, "Log in with Spotify, then paste back the address the login ends on.", cw);
            break;
        case SetupView::Settings:
            step(col, 1, "Scan the code or open http://" + v.ip + "/ on a phone on the same Wi-Fi.", cw);
            step(col, 2, std::string("There you can change the Wi-Fi") + (v.logged_in ? ", log out of Spotify" : ", log in to Spotify") +
                             " or switch the demo on and off.",
                 cw);
            break;
    }
    if (!v.note.empty()) {
        lv_obj_t *n = text(col, v.note, F.small, lv_color_hex(0xFFCF66));
        lv_obj_set_width(n, cw);
        lv_label_set_long_mode(n, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_pad_top(n, 6, 0);
    }

    // The buttons, at the bottom of the column.
    lv_obj_t *grow = box(col);
    lv_obj_set_flex_grow(grow, 1);
    lv_obj_t *row = box(col);
    lv_obj_set_size(row, cw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 18, 0);
    if (v.kind == SetupView::Settings) {
        lv_obj_t *b = button(row, "Back", true);
        lv_obj_add_event_cb(b, [](lv_event_t *) { if (hooked.hooks.back) hooked.hooks.back(); }, LV_EVENT_CLICKED, nullptr);
    }
    if (v.kind == SetupView::Login || v.kind == SetupView::Settings) {
        lv_obj_t *b = button(row, v.demo ? "Stop the demo" : "Try the demo", false);
        lv_obj_add_event_cb(b, [](lv_event_t *) { if (hooked.hooks.demo) hooked.hooks.demo(!hooked.demo); }, LV_EVENT_CLICKED, nullptr);
    }

    if (!qr.empty()) {
        lv_obj_t *card = box(bg);
        lv_obj_set_size(card, qs, qs);
        lv_obj_set_pos(card, W - pad - qs, 110);
        lv_obj_set_style_radius(card, 28, 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(card, lv_color_white(), 0);
        lv_obj_t *code = lv_qrcode_create(card);
        lv_qrcode_set_size(code, qs - 64);
        lv_qrcode_set_dark_color(code, lv_color_hex(0x121212));
        lv_qrcode_set_light_color(code, lv_color_white());
        lv_qrcode_update(code, qr.data(), (uint32_t)qr.size());
        lv_obj_center(code);
        std::string cap = v.kind == SetupView::Hotspot ? "Wi-Fi  " + v.ap + "\nPassword  " + v.ap_pass : "http://" + v.ip + "/";
        lv_obj_t *c = text(bg, cap, F.small, lv_color_white(), LV_OPA_80);
        lv_obj_set_width(c, qs);
        lv_obj_set_style_text_align(c, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_line_space(c, 8, 0);
        lv_obj_set_pos(c, W - pad - qs, 110 + qs + 24);
    }
}

}  // namespace ui
