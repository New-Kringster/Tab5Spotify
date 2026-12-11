// The demo: two made-up songs with made-up lyrics and covers, played on the Tab5's own clock, so the
// player and the lyrics can be tried without a Spotify login. The controls work on it.
#pragma once
#include "lyrics.h"
#include "model.h"

namespace ui {

struct Demo {
    int track = 0;           // 0, 1
    bool playing = true;
    int32_t pos = 0;         // ms at pos_at
    uint32_t pos_at = 0;
    Song songs[2];
    std::shared_ptr<const std::vector<uint16_t>> covers[2];
    uint32_t colours[2] = {};
};

void demo_start(Demo &d, uint32_t now);
// The player as the demo has it now; true when the track changed since the last call (the caller
// sends the new song's lyrics).
[[nodiscard]] bool demo_state(Demo &d, SpState &s, uint32_t now);
void demo_command(Demo &d, const std::string &cmd, int ms, uint32_t now);   // playpause | next | prev | seek

}  // namespace ui
