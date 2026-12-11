// The Now Playing page: a Spotify-like card (cover, title, artist, progress, controls, the line
// being sung) that opens full-screen kinetic lyrics (lyrics.h). The app feeds it through ui_sp*.
#pragma once
#include "model.h"
#include "lyrics.h"
#include <functional>

namespace ui {

struct SpHooks {
    std::function<void(const std::string &cmd, int ms)> cmd;   // playpause | next | prev | seek (ms)
    std::function<void()> settings;                            // the gear in the corner
};

void sp_attach(lv_obj_t *scr, const SpHooks &hooks);   // a new screen: forget every object
// The page at (x, y, w, h) of parent. snapshot: draw the cover from s at once (host renders).
void sp_page(lv_obj_t *parent, int x, int y, int w, int h, int radius, const SpState &s, bool snapshot);

void ui_sp(const SpState &s);            // an sp message or a new cover: update the page in place
void ui_sp_lyrics(const Song &song);     // the lyr message for the track playing
void ui_sp_tick(uint32_t now);           // every loop: progress, the lyric line, the lyrics view
bool ui_sp_lyrics_open();
void ui_sp_open_lyrics(bool open);
void ui_sp_style(int style);             // -1: the song's own (ly_style_for), else force one
LyStats ui_sp_stats();
int ui_sp_style_now();
void ui_sp_sim(int32_t from_ms, uint32_t now);   // debug: the lyrics on a local clock from from_ms (-1: off)
Song ly_fixture(int which);      // the made-up songs (1 English; 2 Korean, Japanese, brackets)
void ui_sp_fixture(int which);   // debug: the lyrics play a made-up song, the same every run; 0: off

}  // namespace ui
