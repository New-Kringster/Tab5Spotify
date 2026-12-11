// Lyrics from LRCLIB (https://lrclib.net), as the lyr message the lyrics view takes (lyrics.h,
// parse_lyr): every line with its start, its end and a start time for every word.
//
// LRCLIB's word times when it has them (hasWordSync and its "lyricsfile"), else line times (LRC)
// with each word's start estimated from its syllables, else plain lyrics. Ported from a TypeScript
// version (which came from CoreS3 Lyrics); the host test (src/host/test.cpp) holds this code to
// that one's recorded output. Pure C++ and ArduinoJson: no network here, the caller
// passes a getter.
#pragma once
#include <ArduinoJson.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lrclib {

struct RawLine {
    double ms = 0;
    bool has_end = false;
    double end = 0;
    std::string text;
    bool has_w = false;
    std::vector<double> w;   // LRCLIB's word times, one per word of text
};
struct Lyrics {
    std::string state = "none";   // synced | plain | none | instrumental | error
    bool words = false;           // some line has LRCLIB's word times
    std::vector<RawLine> lines;
};
struct Track { std::string artist, title, album; int32_t dur_ms = 0; };

// One GET. status 0: no answer (network down, timeout); body: the response when status is 2xx.
struct Answer { int status = 0; std::string body; };
using Getter = std::function<void(const std::string &url, Answer &out)>;

// The lookups LRCLIB is asked, in order: /api/get with artist, title, album and duration, then
// with the cleaned title; if that finds nothing, or nothing word-timed, /api/search and the best
// close match (word-timed, then synced, then anything within 8 s of the duration).
// json: allocator for the parsed answers (the Tab5 passes a PSRAM one), or null for the default.
Lyrics fetch(const Track &t, const Getter &get, ArduinoJson::Allocator *json = nullptr);

// The lyr message: {"t":"lyr","id":...,"state":...,"words":...,"lines":[{"ms","end","text","w"}]},
// at most 200 lines and 60 KB.
std::string lyr_message(const std::string &id, const Lyrics &l, int32_t dur_ms);

// The pieces, for tests.
std::string tidy(const std::string &s);
std::vector<std::string> words_of(const std::string &text);
std::string clean_title(const std::string &name);
std::string first_artist(const std::string &artists);
int syllables(const std::string &word);
std::vector<double> estimate_words(const std::string &text, double start, double next);
std::vector<RawLine> parse_lrc(const std::string &lrc);
std::string yaml_scalar(const std::string &v);
bool parse_lyricsfile(const std::string &yaml, std::vector<RawLine> &out);
Lyrics from_record(JsonObjectConst o);
std::string url_encode(const std::string &s);   // application/x-www-form-urlencoded, as URLSearchParams
std::string json_string(const std::string &s);  // as JSON.stringify

}  // namespace lrclib
