#include "lrclib.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace lrclib {

namespace {

const char *const API = "https://lrclib.net/api";
constexpr size_t MAX_LINES = 200, MAX_LYR_BYTES = 60 * 1024;
constexpr double SLOWEST_SYLLABLE = 0.55, WORD_GAP = 0.35;

// UTF-8, one code point at a time (a stray byte counts as itself).
uint32_t next_cp(const std::string &s, size_t &i) {
    const uint8_t c = (uint8_t)s[i];
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (i + n > s.size()) n = 1;
    uint32_t cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
    for (int k = 1; k < n; k++) cp = cp << 6 | ((uint8_t)s[i + k] & 0x3F);
    i += n;
    return cp;
}
void put_cp(std::string &o, uint32_t cp) {
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) o += (char)(0xC0 | cp >> 6), o += (char)(0x80 | (cp & 0x3F));
    else if (cp < 0x10000) o += (char)(0xE0 | cp >> 12), o += (char)(0x80 | ((cp >> 6) & 0x3F)), o += (char)(0x80 | (cp & 0x3F));
    else o += (char)(0xF0 | cp >> 18), o += (char)(0x80 | ((cp >> 12) & 0x3F)), o += (char)(0x80 | ((cp >> 6) & 0x3F)), o += (char)(0x80 | (cp & 0x3F));
}
// parseInt(v.slice(at, at + n), 16): the hex digits at the front, false when there are none.
bool read_hex(const std::string &v, size_t at, int n, uint32_t &cp) {
    cp = 0;
    int got = 0;
    for (size_t k = at; k < v.size() && k < at + n && isxdigit((unsigned char)v[k]); k++, got++)
        cp = cp * 16 + (uint32_t)(isdigit((unsigned char)v[k]) ? v[k] - '0' : tolower((unsigned char)v[k]) - 'a' + 10);
    return got > 0;
}
// JavaScript's \s.
bool js_space(uint32_t cp) {
    return cp == ' ' || (cp >= 0x09 && cp <= 0x0D) || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
           cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000 || cp == 0xFEFF;
}
std::string trim_start(const std::string &s) {
    size_t i = 0;
    while (i < s.size()) {
        size_t j = i;
        if (!js_space(next_cp(s, j))) break;
        i = j;
    }
    return s.substr(i);
}
bool blank(const std::string &s) { return tidy(s).empty(); }
bool starts(const std::string &s, const char *p) { return s.compare(0, strlen(p), p) == 0; }
// JavaScript's Math.round.
double js_round(double x) {
    double r = std::floor(x);
    return x - r >= 0.5 ? r + 1 : r;
}
// JavaScript's Number(string): blank is 0, anything not wholly a number NaN.
double js_number(const std::string &s) {
    const std::string t = tidy(s);
    if (t.empty()) return 0;
    char *end = nullptr;
    const double v = strtod(t.c_str(), &end);
    return end && *end == 0 ? v : NAN;
}
double or_zero(double v) { return std::isnan(v) || v == 0 ? 0 : v; }   // `Number(x) || 0`
// A JSON value as JavaScript would test it.
bool truthy(JsonVariantConst v) {
    if (v.isNull()) return false;
    if (v.is<bool>()) return v.as<bool>();
    if (v.is<const char *>()) return v.as<const char *>()[0] != 0;
    if (v.is<double>()) { const double d = v.as<double>(); return d != 0 && !std::isnan(d); }
    return true;   // objects and arrays
}
std::string str_of(JsonVariantConst v) { return v.is<const char *>() ? std::string(v.as<const char *>()) : std::string(); }
double number_of(JsonVariantConst v) {   // Number(x ?? 0)
    if (v.isNull()) return 0;
    if (v.is<bool>()) return v.as<bool>() ? 1 : 0;
    if (v.is<const char *>()) return js_number(v.as<const char *>());
    if (v.is<double>()) return v.as<double>();
    return NAN;
}
// A number as JSON.stringify writes it.
std::string json_number(double v) {
    char b[40];
    if (std::isfinite(v) && v == std::floor(v) && std::fabs(v) < 1e15) { snprintf(b, sizeof b, "%lld", (long long)v); return b; }
    if (!std::isfinite(v)) return "null";
    for (int p = 1; p <= 17; p++) {
        snprintf(b, sizeof b, "%.*g", p, v);
        if (strtod(b, nullptr) == v) break;
    }
    return b;
}
std::string query(std::initializer_list<std::pair<const char *, std::string>> kv) {
    std::string o;
    for (auto &p : kv) {
        if (!o.empty()) o += '&';
        o += p.first;
        o += '=';
        o += url_encode(p.second);
    }
    return o;
}

}  // namespace

std::string tidy(const std::string &s) {
    std::string o;
    bool gap = false;
    for (size_t i = 0; i < s.size();) {
        const size_t at = i;
        const uint32_t cp = next_cp(s, i);
        if (js_space(cp)) { gap = true; continue; }
        if (gap && !o.empty()) o += ' ';
        gap = false;
        o.append(s, at, i - at);
    }
    return o;
}

std::vector<std::string> words_of(const std::string &text) {
    std::vector<std::string> w;
    if (text.empty()) return w;
    size_t a = 0;
    for (;;) {
        const size_t b = text.find(' ', a);
        w.push_back(text.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return w;
}

std::string clean_title(const std::string &name) {
    std::string s = name;
    for (const char *cut : {" - ", " (feat", " (with", " [", " (Remaster", " (From"}) {
        const size_t i = s.find(cut);
        if (i != std::string::npos && i > 0) s = s.substr(0, i);
    }
    return s;
}

std::string first_artist(const std::string &artists) {
    const size_t i = artists.find(", ");
    return i == std::string::npos ? artists : artists.substr(0, i);
}

int syllables(const std::string &word) {
    int n = 0;
    bool in_vowel = false;
    for (size_t i = 0; i < word.size();) {
        const uint32_t cp = next_cp(word, i);
        const bool v = (cp < 0x80 && strchr("aeiouyAEIOUY", (int)cp) && cp) || cp >= 0xC0;
        if (v && !in_vowel) n++;
        in_vowel = v;
    }
    return n;
}

// LRCLIB only times whole lines, so the words are estimated: the line is sung from its start until
// shortly before the next line, each word taking a share by its syllables plus a little for the
// gap after it. A long gap after the line (a solo, a breath) is not spread over the words: a line
// is sung at no slower than SLOWEST_SYLLABLE.
std::vector<double> estimate_words(const std::string &text, double start, double next) {
    const std::vector<std::string> words = words_of(text);
    std::vector<double> w;
    if (words.empty()) return w;
    std::vector<int> syl;
    double total = 0, all = 0;
    for (auto &x : words) {
        const int s = syllables(x);
        syl.push_back(s);
        total = total + s + WORD_GAP;
        all = all + s;
    }
    const double gap = std::max(0.0, next - start);
    const double span = std::max(250.0, std::min(gap - std::min(400.0, gap / 8), all * SLOWEST_SYLLABLE * 1000 + 300));
    double at = 0;
    for (int s : syl) {
        w.push_back(js_round(start + (span * at) / total));
        at += s + WORD_GAP;
    }
    return w;
}

// LRC: one or more [mm:ss.xx] in front of each line's words. Repeated stamps on one line
// ("[00:12][01:30]chorus") give the line twice, so the result is sorted.
std::vector<RawLine> parse_lrc(const std::string &lrc) {
    std::vector<RawLine> out;
    size_t a = 0;
    while (a <= lrc.size()) {
        size_t b = lrc.find('\n', a);
        if (b == std::string::npos) b = lrc.size();
        const std::string line = lrc.substr(a, b - a);
        a = b + 1;
        size_t p = 0;
        std::vector<double> stamps;
        auto digits = [&](size_t &q, std::string &d) {
            d.clear();
            while (q < line.size() && line[q] >= '0' && line[q] <= '9') d += line[q++];
            return !d.empty();
        };
        for (;;) {
            size_t q = p;
            std::string m1, m2, m3;
            if (q >= line.size() || line[q] != '[') break;
            q++;
            if (!digits(q, m1) || q >= line.size() || line[q] != ':') break;
            q++;
            if (!digits(q, m2)) break;
            if (q < line.size() && (line[q] == '.' || line[q] == ':')) {
                size_t r = q + 1;
                std::string d;
                if (digits(r, d) && r < line.size() && line[r] == ']') m3 = d, q = r;
            }
            if (q >= line.size() || line[q] != ']') break;
            q++;
            std::string frac = m3.substr(0, 3);
            while (frac.size() < 3) frac += '0';
            stamps.push_back((atof(m1.c_str()) * 60 + atof(m2.c_str())) * 1000 + atof(frac.c_str()));
            p = q;
        }
        const std::string text = tidy(line.substr(p));
        for (double ms : stamps) {
            RawLine l;
            l.ms = ms;
            l.text = text;
            out.push_back(l);
        }
        if (b == lrc.size()) break;
    }
    std::stable_sort(out.begin(), out.end(), [](const RawLine &x, const RawLine &y) { return x.ms < y.ms; });
    return out;
}

// The value after "key: " on one YAML line: plain, 'single' ('' is a quote) or "double".
std::string yaml_scalar(const std::string &v) {
    std::string out;
    if (!v.empty() && v[0] == '\'') {
        for (size_t i = 1; i < v.size(); i++) {
            if (v[i] == '\'') {
                if (i + 1 < v.size() && v[i + 1] == '\'') out += '\'', i++;
                else break;
            } else out += v[i];
        }
        return out;
    }
    if (!v.empty() && v[0] == '"') {
        for (size_t i = 1; i < v.size() && v[i] != '"'; i++) {
            if (v[i] != '\\' || i + 1 >= v.size()) { out += v[i]; continue; }
            const char c = v[++i];
            const int hex = c == 'x' ? 2 : c == 'u' ? 4 : c == 'U' ? 8 : 0;
            if (hex) {
                uint32_t cp = 0;
                const bool got = read_hex(v, i + 1, hex, cp);
                i += hex;
                // A \uD83D\uDE00 pair is one character, as it is in a JavaScript string.
                uint32_t lo = 0;
                if (got && cp >= 0xD800 && cp < 0xDC00 && i + 2 < v.size() && v[i + 1] == '\\' && v[i + 2] == 'u' &&
                    read_hex(v, i + 3, 4, lo) && lo >= 0xDC00 && lo < 0xE000)
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00), i += 6;
                if (got && cp != 0xFEFF && cp <= 0x10FFFF) put_cp(out, cp);   // drop a stray byte-order mark
            } else out += (c == 'n' || c == 't') ? ' ' : c;
        }
        return out;
    }
    size_t e = v.size();
    while (e > 0 && (v[e - 1] == ' ' || v[e - 1] == '\r')) e--;
    return v.substr(0, e);
}

// LRCLIB's lyricsfile is YAML in a fixed shape; the lines and their words are all we read:
//   lines:
//   - text: Where'd all the time go?
//     start_ms: 28300
//     end_ms: 30100
//     words:
//     - text: 'Where''d '
//       start_ms: 28300
// A word entry may hold several words or part of one ("beau", "tiful "), so a word's time is that
// of the entry it starts in. A line whose word count doesn't match its text gets no word times
// (and is estimated later). False when there are no lines.
bool parse_lyricsfile(const std::string &yaml, std::vector<RawLine> &out) {
    out.clear();
    std::vector<std::string> rows;
    for (size_t a = 0;;) {
        const size_t b = yaml.find('\n', a);
        rows.push_back(yaml.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    size_t at = 0;
    for (; at < rows.size(); at++)
        if (starts(rows[at], "lines:") && blank(rows[at].substr(6))) break;
    if (at == rows.size()) return false;
    struct Cur { std::string text; double ms = -1; bool has_end = false; double end = 0; std::vector<double> times; };
    bool have = false, have_word = false, at_word_start = true;
    Cur cur;
    std::string word;
    auto finish = [&]() {
        if (!have || cur.ms < 0) return;
        RawLine line;
        line.ms = cur.ms;
        line.text = tidy(cur.text);
        const size_t n = words_of(line.text).size();
        if (cur.has_end && cur.end >= cur.ms) line.has_end = true, line.end = cur.end;
        if (n > 0 && cur.times.size() == n) line.has_w = true, line.w = cur.times;
        out.push_back(line);
    };
    for (size_t r = at + 1; r < rows.size(); r++) {
        const std::string &row = rows[r];
        size_t indent = 0;
        while (indent < row.size() && row[indent] == ' ') indent++;
        const std::string k = row.substr(indent);
        const bool top_key = indent == 0 && !blank(k) && !starts(k, "- ");
        if (indent == 0 && starts(k, "- text:")) {   // a new line
            finish();
            have = true;
            cur = Cur();
            cur.text = yaml_scalar(trim_start(k.substr(7)));
            have_word = false;
            at_word_start = true;
        } else if (!have) {
            if (top_key) break;
        } else if (indent == 2 && starts(k, "start_ms:")) cur.ms = or_zero(js_number(k.substr(9)));
        else if (indent == 2 && starts(k, "end_ms:")) cur.has_end = true, cur.end = or_zero(js_number(k.substr(7)));
        else if (indent == 2 && starts(k, "- text:")) word = yaml_scalar(trim_start(k.substr(7))), have_word = true;   // a word, its time next
        else if (indent == 4 && starts(k, "start_ms:") && have_word && !word.empty()) {
            const double ms = or_zero(js_number(k.substr(9)));
            for (size_t i = 0; i < word.size();) {   // every word that starts in this entry gets its time
                const bool space = js_space(next_cp(word, i));
                if (!space && at_word_start) cur.times.push_back(ms);
                at_word_start = space;
            }
            have_word = false;
        } else if (top_key) break;   // the next top-level key: the lines are over
    }
    finish();
    return !out.empty();
}

// From LRCLIB's record: the lyricsfile when it has word times, else syncedLyrics, else plain.
Lyrics from_record(JsonObjectConst o) {
    Lyrics l;
    const std::string file = str_of(o["lyricsfile"]);
    if (o["hasWordSync"].is<bool>() && o["hasWordSync"].as<bool>() && !file.empty() && parse_lyricsfile(file, l.lines)) {
        l.state = "synced";
        l.words = std::any_of(l.lines.begin(), l.lines.end(), [](const RawLine &x) { return x.has_w; });
        return l;
    }
    l.lines.clear();
    const std::string synced = str_of(o["syncedLyrics"]);
    if (!synced.empty()) {
        l.lines = parse_lrc(synced);
        l.state = l.lines.empty() ? "none" : "synced";
        return l;
    }
    const std::string plain = str_of(o["plainLyrics"]);
    if (!plain.empty()) {
        l.state = "plain";
        for (size_t a = 0;;) {
            const size_t b = plain.find('\n', a);
            RawLine r;
            r.text = tidy(plain.substr(a, b == std::string::npos ? std::string::npos : b - a));
            l.lines.push_back(r);
            if (b == std::string::npos) break;
            a = b + 1;
        }
        return l;
    }
    l.state = o["instrumental"].is<bool>() && o["instrumental"].as<bool>() ? "instrumental" : "none";
    return l;
}

Lyrics fetch(const Track &t, const Getter &get, ArduinoJson::Allocator *alloc) {
    const std::string sec = json_number(js_round(t.dur_ms / 1000.0)), artist = first_artist(t.artist), clean = clean_title(t.title);
    const std::string urls[] = {
        std::string(API) + "/get?" + query({{"artist_name", artist}, {"track_name", t.title}, {"album_name", t.album}, {"duration", sec}}),
        std::string(API) + "/get?" + query({{"artist_name", artist}, {"track_name", clean}, {"duration", sec}}),
    };
    // Only what from_record and the search read: the rest of a record is most of its bytes.
    JsonDocument filter;
    for (const char *k : {"lyricsfile", "hasWordSync", "syncedLyrics", "plainLyrics", "instrumental", "duration"}) filter[k] = true;
    Lyrics got;
    bool have = false, answered = false;
    Answer r;
    for (const std::string &url : urls) {
        get(url, r);
        if (r.status) answered = true;
        if (r.status != 200) continue;
        JsonDocument doc(alloc ? alloc : ArduinoJson::detail::DefaultAllocator::instance());
        if (deserializeJson(doc, r.body, DeserializationOption::Filter(filter)) || !doc.is<JsonObjectConst>()) continue;
        got = from_record(doc.as<JsonObjectConst>());
        have = true;
        break;
    }
    if (answered && (!have || !got.words)) {
        get(std::string(API) + "/search?" + query({{"artist_name", artist}, {"track_name", clean}}), r);
        JsonDocument arr;
        arr[0] = filter;
        JsonDocument doc(alloc ? alloc : ArduinoJson::detail::DefaultAllocator::instance());
        if (r.status == 200 && !deserializeJson(doc, r.body, DeserializationOption::Filter(arr)) && doc.is<JsonArrayConst>()) {
            JsonObjectConst pick;
            int best = 0;
            for (JsonVariantConst x : doc.as<JsonArrayConst>()) {
                if (!truthy(x) || std::fabs(number_of(x["duration"]) - t.dur_ms / 1000.0) >= 8) continue;   // NaN passes, as in JS
                const int score = (x["hasWordSync"].is<bool>() && x["hasWordSync"].as<bool>() && truthy(x["lyricsfile"])) ? 3 : truthy(x["syncedLyrics"]) ? 2 : 1;
                if (score > best) best = score, pick = x.as<JsonObjectConst>();
            }
            if (!pick.isNull() && (!have || best == 3)) got = from_record(pick), have = true;
        }
    }
    if (!have) got = Lyrics(), got.state = answered ? "none" : "error";
    r.body.clear();
    r.body.shrink_to_fit();
    return got;
}

std::string url_encode(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '*' || c == '-' || c == '.' || c == '_') o += (char)c;
        else if (c == ' ') o += '+';
        else o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}

std::string json_string(const std::string &s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\b': o += "\\b"; break;
            case '\f': o += "\\f"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
                else o += (char)c;
        }
    }
    return o + "\"";
}

std::string lyr_message(const std::string &id, const Lyrics &l, int32_t dur_ms) {
    // Every line's end and word starts. end: LRCLIB's end_ms, else the next line's start minus a
    // little, capped at 6 s after the last word. w: one start per word of text, never decreasing.
    std::vector<std::string> parts;
    const size_t n = std::min(l.lines.size(), MAX_LINES);
    for (size_t i = 0; i < n; i++) {
        const RawLine &r = l.lines[i];
        const size_t nw = words_of(r.text).size();
        double ms = 0, end = 0;
        std::vector<double> w;
        if (l.state != "synced") w.assign(nw, 0);
        else {
            ms = r.ms;
            const double next = i + 1 < l.lines.size() ? l.lines[i + 1].ms : std::max<double>(dur_ms, r.ms + 4000);
            w = r.has_w && r.w.size() == nw ? r.w : estimate_words(r.text, r.ms, next);
            double prev = r.ms;
            for (double &x : w) x = prev = std::max(prev, js_round(x));
            const double last = w.empty() ? r.ms : w.back();
            const double gap = std::max(0.0, next - r.ms);
            end = r.has_end ? r.end : nw ? std::min(next - std::min(200.0, gap / 10), last + 6000) : next;
            end = js_round(std::max({end, last, r.ms}));
        }
        std::string p = "{\"ms\":" + json_number(ms) + ",\"end\":" + json_number(end) + ",\"text\":" + json_string(r.text) + ",\"w\":[";
        for (size_t k = 0; k < w.size(); k++) p += (k ? "," : "") + json_number(w[k]);
        parts.push_back(p + "]}");
    }
    const std::string head = "{\"t\":\"lyr\",\"id\":" + json_string(id) + ",\"state\":" + json_string(l.state) + ",\"words\":" + (l.words ? "true" : "false") + ",\"lines\":[";
    size_t bytes = head.size() + 2;   // "]}"
    for (size_t k = 0; k < parts.size(); k++) bytes += parts[k].size() + (k ? 1 : 0);
    while (!parts.empty() && bytes > MAX_LYR_BYTES) bytes -= parts.back().size() + (parts.size() > 1 ? 1 : 0), parts.pop_back();
    std::string o = head;
    for (size_t k = 0; k < parts.size(); k++) o += (k ? "," : "") + parts[k];
    return o + "]}";
}

}  // namespace lrclib
