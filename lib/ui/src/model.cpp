#include "model.h"
#include <ArduinoJson.h>

namespace ui {

bool apply_sp(SpState &s, const char *json, size_t len, uint32_t now) {
    JsonDocument doc;
    if (deserializeJson(doc, json, len)) return false;
    s.known = true;
    s.ok = doc["ok"] | false;
    s.err = doc["err"] | "";
    s.hint = doc["hint"] | "";
    s.id = doc["id"] | "";
    s.title = doc["title"] | "";
    s.artist = doc["artist"] | "";
    s.album = doc["album"] | "";
    s.device = doc["device"] | "";
    s.dur = doc["dur"] | 0;
    s.pos = doc["pos"] | 0;
    s.pos_at = now;
    s.playing = doc["playing"] | false;
    s.art = doc["art"] | 0u;
    return true;
}

}  // namespace ui
