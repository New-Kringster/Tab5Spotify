// What the player shows: the song playing on Spotify and its cover. The network task describes it
// as a {"t":"sp"} message (README, "Messages"); the UI task applies it here and draws from it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ui {

struct SpState {
    bool known = false, ok = false;   // known: a message came; ok: something is playing or paused
    std::string err;                  // !ok: why nothing plays ("Log in on the setup page", ...)
    std::string hint;                 // !ok: what to do about it, under the title
    std::string id, title, artist, album, device;
    int32_t dur = 0, pos = 0;
    uint32_t pos_at = 0;              // lv_tick when `pos` was the position
    bool playing = false;
    uint32_t art = 0;                 // the cover the message names (0: none)
    std::shared_ptr<const std::vector<uint16_t>> cover;   // RGB565 pixels of cover_id, or null
    int cover_w = 0, cover_h = 0;
    uint32_t cover_id = 0;
    uint32_t colour = 0x535353;       // the cover's colour (ly_cover_colour)
    int32_t position(uint32_t now) const {
        if (!playing) return pos;
        int32_t p = pos + (int32_t)(now - pos_at);
        return dur > 0 && p > dur ? dur : p;
    }
};

// The sp message; `now` is lv_tick at receipt. Keeps the cover (the caller matches art ids).
bool apply_sp(SpState &s, const char *json, size_t len, uint32_t now);

}  // namespace ui
