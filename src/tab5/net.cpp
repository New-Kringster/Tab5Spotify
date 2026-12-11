// The network task. Ported from Captain Spotify (M5Stack Chain Captain), which talks to Spotify the
// same way: Authorization Code with PKCE against the user's own Client ID, the login finished by
// pasting the redirect address back into the setup page, the rotating refresh token kept in NVS.
#include "net.h"
#include "console.h"
#include "lrclib.h"
#include "secrets.h"

#include <ArduinoJson.h>
#include <DNSServer.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace net {
namespace {

using console::logf;

// --- Shared state ---------------------------------------------------------------------------

SemaphoreHandle_t lock;
Status st;
QueueHandle_t outQ, cmdQ;
struct CmdMsg { char cmd[12]; int ms; };
volatile bool demo = false, wantHotspot = false, wantRejoin = false, wantLogout = false;

template <class F>
void locked(F f) {
    xSemaphoreTake(lock, portMAX_DELAY);
    f();
    st.version++;
    xSemaphoreGive(lock);
}

void copyStr(char *dst, size_t n, const char *src) { strlcpy(dst, src ? src : "", n); }

void note(const char *text) {
    logf("net: %s", text);
    locked([&] {
        copyStr(st.note, sizeof st.note, text);
        st.note_ms = millis();
    });
}

void setPhase(Phase p) {
    locked([&] { st.phase = p; });
}

void post(Msg *m) {
    if (xQueueSend(outQ, &m, pdMS_TO_TICKS(200)) != pdTRUE) {
        logf("net: UI not taking messages, dropped one (kind %d)", (int)m->kind);
        delete m;
    }
}

// --- Settings (NVS "spotify") -------------------------------------------------------------

constexpr const char *kRedirect = "http://127.0.0.1:8888/callback";
constexpr const char *kScopes = "user-read-playback-state user-modify-playback-state user-read-currently-playing";

struct Settings {
    char ssid[33] = "", pass[65] = "", clientId[40] = "", refresh[200] = "", verifier[72] = "", state[12] = "";
} cfg;

void loadSettings() {
    Preferences p;
    p.begin("spotify", true);
    copyStr(cfg.ssid, sizeof cfg.ssid, p.getString("ssid", "").c_str());
    copyStr(cfg.pass, sizeof cfg.pass, p.getString("pass", "").c_str());
    copyStr(cfg.clientId, sizeof cfg.clientId, p.getString("client", SEED_SPOTIFY_CLIENT_ID).c_str());
    copyStr(cfg.refresh, sizeof cfg.refresh, p.getString("refresh", "").c_str());
    copyStr(cfg.verifier, sizeof cfg.verifier, p.getString("verifier", "").c_str());
    copyStr(cfg.state, sizeof cfg.state, p.getString("state", "").c_str());
    p.end();
}

void saveSetting(const char *key, const char *value) {
    Preferences p;
    p.begin("spotify", false);
    p.putString(key, value);
    p.end();
}

// --- HTTPS --------------------------------------------------------------------------------

// Growable PSRAM buffer that HTTPClient writes a body into (chunked or not).
struct Buf : public Stream {   // HTTPClient::writeToStream wants a Stream; only the Print half is used
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    uint8_t *data = nullptr;
    size_t len = 0, cap = 0;
    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t *p, size_t n) override {
        if (len + n + 1 > cap) {
            const size_t want = std::max(cap * 2, len + n + 1024);
            uint8_t *d = (uint8_t *)heap_caps_realloc(data, want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!d) return 0;
            data = d;
            cap = want;
        }
        memcpy(data + len, p, n);
        len += n;
        data[len] = 0;
        return n;
    }
    void clear() {
        len = 0;
        if (data) data[0] = 0;
    }
    void release() {
        heap_caps_free(data);
        data = nullptr;
        len = cap = 0;
    }
    const char *str() const { return data ? (const char *)data : ""; }
};

struct SpiRamAllocator : ArduinoJson::Allocator {
    void *allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
    void deallocate(void *p) override { heap_caps_free(p); }
    void *reallocate(void *p, size_t n) override { return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
} psramAlloc;

// A TLS client with a deadline for the whole request. HTTPClient reads a body in a loop that only
// ends when the connection closes or the body is complete; a server that stalls with the connection
// open would keep it spinning. Past the deadline it reports "disconnected".
class DeadlineClient : public NetworkClientSecure {
   public:
    uint32_t deadline = 0;   // millis(), 0 = none
    bool expired() const { return deadline && (int32_t)(millis() - deadline) >= 0; }
    uint8_t connected() override { return expired() ? 0 : NetworkClientSecure::connected(); }
    int available() override { return expired() ? 0 : NetworkClientSecure::available(); }
    int read(uint8_t *buf, size_t size) override {
        const int r = NetworkClientSecure::read(buf, size);
        if (r <= 0) delay(1);   // nothing yet: let other tasks run while the caller waits
        return r;
    }
};
DeadlineClient *tls;
char tlsHost[48] = "";
uint32_t retryAfterS = 0;

// One HTTPS exchange; the body (if any) lands in `out`. Keeps the TLS session open between calls to
// the same host (a handshake costs about a second and 40 KB of internal RAM).
int https(const char *method, const char *url, const char *body, const char *type, const char *bearer, Buf &out,
          uint32_t timeoutMs = 9000) {
    out.clear();
    char host[48] = "";
    if (const char *h = strstr(url, "://")) {
        h += 3;
        const size_t n = strcspn(h, "/:?");
        copyStr(host, std::min(sizeof host, n + 1), h);
    }
    if (strcmp(host, tlsHost) != 0) {
        tls->stop();
        copyStr(tlsHost, sizeof tlsHost, host);
    }
    HTTPClient http;
    http.setReuse(true);
    http.setTimeout(timeoutMs);
    http.setConnectTimeout(6000);
    http.setUserAgent("Tab5Spotify/1.0 (M5Stack Tab5; https://github.com/New-Kringster/Tab5Spotify)");
    if (!http.begin(*tls, url)) return -1;
    const char *keep[] = {"Retry-After"};
    http.collectHeaders(keep, 1);
    if (bearer) http.addHeader("Authorization", String("Bearer ") + bearer);
    const size_t blen = body ? strlen(body) : 0;
    if (type) http.addHeader("Content-Type", type);
    tls->deadline = millis() + 6000 + timeoutMs;   // connect, then the whole answer
    int code;
    if (strcmp(method, "GET") == 0) {
        code = http.GET();
    } else {
        if (!blen) http.addHeader("Content-Length", "0");   // Spotify answers 411 without it
        code = http.sendRequest(method, (uint8_t *)(body ? body : ""), blen);
    }
    if (code > 0) {
        // A 204 has no body. Sent without a length on a kept-alive connection, HTTPClient would wait
        // for the server to close it.
        if (http.getSize() != 0 && code != 204) http.writeToStream(&out);
        retryAfterS = http.header("Retry-After").toInt();
    }
    http.end();
    if (tls->expired()) {   // ran out of time mid-answer: what arrived is incomplete
        logf("net: %s %.60s took too long, dropped", method, url);
        code = HTTPC_ERROR_READ_TIMEOUT;
        out.clear();
    }
    tls->deadline = 0;
    if (code <= 0) {   // transport failure: drop the session so the next call starts clean
        tls->stop();
        tlsHost[0] = 0;
    }
    return code;
}

String urlEncode(const char *s) {
    static const char *hex = "0123456789ABCDEF";
    String o;
    for (; *s; s++) {
        const uint8_t c = *s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}

// --- Spotify auth (Authorization Code with PKCE) ------------------------------------------

char access[400] = "";
uint32_t accessUntil = 0;
Buf body;

void base64url(const uint8_t *in, size_t n, char *out) {
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = in[i] << 16 | (i + 1 < n ? in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = t[(v >> 18) & 63];
        out[o++] = t[(v >> 12) & 63];
        if (i + 1 < n) out[o++] = t[(v >> 6) & 63];
        if (i + 2 < n) out[o++] = t[v & 63];
    }
    out[o] = 0;
}

String authorizeUrl() {
    static const char *chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    for (int i = 0; i < 64; i++) cfg.verifier[i] = chars[esp_random() % 62];
    cfg.verifier[64] = 0;
    for (int i = 0; i < 10; i++) cfg.state[i] = chars[esp_random() % 62];
    cfg.state[10] = 0;
    saveSetting("verifier", cfg.verifier);   // survives a reset between login and paste
    saveSetting("state", cfg.state);
    uint8_t hash[32];
    mbedtls_sha256((const uint8_t *)cfg.verifier, 64, hash, 0);
    char challenge[48];
    base64url(hash, 32, challenge);
    return String("https://accounts.spotify.com/authorize?response_type=code&client_id=") + urlEncode(cfg.clientId) +
           "&scope=" + urlEncode(kScopes) + "&redirect_uri=" + urlEncode(kRedirect) +
           "&code_challenge_method=S256&code_challenge=" + challenge + "&state=" + cfg.state;
}

bool takeTokens(const char *json, String *error) {
    JsonDocument doc(&psramAlloc);
    if (deserializeJson(doc, json)) {
        *error = "Spotify sent an unreadable answer";
        return false;
    }
    const char *a = doc["access_token"] | "";
    if (!a[0]) {
        *error = String("Spotify said: ") + (doc["error_description"] | doc["error"] | "no token");
        return false;
    }
    copyStr(access, sizeof access, a);
    accessUntil = millis() + (doc["expires_in"] | 3600) * 1000UL;
    const char *r = doc["refresh_token"] | "";
    if (r[0] && strcmp(r, cfg.refresh) != 0) {   // PKCE refresh tokens rotate: keep the newest
        copyStr(cfg.refresh, sizeof cfg.refresh, r);
        saveSetting("refresh", cfg.refresh);
    }
    return true;
}

bool exchangeCode(const char *code, String *error) {
    const String form = String("grant_type=authorization_code&code=") + urlEncode(code) + "&redirect_uri=" + urlEncode(kRedirect) +
                        "&client_id=" + urlEncode(cfg.clientId) + "&code_verifier=" + cfg.verifier;
    const int status = https("POST", "https://accounts.spotify.com/api/token", form.c_str(), "application/x-www-form-urlencoded", nullptr, body);
    if (status <= 0) {
        *error = "Could not reach Spotify";
        return false;
    }
    return takeTokens(body.str(), error);
}

// False when there is no usable token; a refused refresh token logs out.
bool ensureToken() {
    if (access[0] && (int32_t)(accessUntil - millis()) > 60000) return true;
    if (!cfg.refresh[0] || !cfg.clientId[0]) return false;
    const String form = String("grant_type=refresh_token&refresh_token=") + urlEncode(cfg.refresh) + "&client_id=" + urlEncode(cfg.clientId);
    const int status = https("POST", "https://accounts.spotify.com/api/token", form.c_str(), "application/x-www-form-urlencoded", nullptr, body);
    String error;
    if (status == 200 && takeTokens(body.str(), &error)) return true;
    if (status == 400 || status == 401) {   // revoked, expired, or the app behind the Client ID is gone
        logf("net: refresh refused (%d): %.200s", status, body.str());
        cfg.refresh[0] = 0;
        saveSetting("refresh", "");
        // invalid_client: Spotify has no app with this Client ID any more (deleted or disabled), so
        // logging in again won't help until a new app's Client ID is saved.
        note(strstr(body.str(), "invalid_client") ? "Spotify no longer has this app: make a new one"
                                                  : "Spotify login expired: log in again");
    } else {
        logf("net: token refresh failed (%d)", status);
    }
    access[0] = 0;
    return false;
}

// One Web API call with the token; retries once on 401.
int api(const char *method, const char *path, const char *json = nullptr) {
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!ensureToken()) return -2;
        const String url = String("https://api.spotify.com/v1") + path;
        const int code = https(method, url.c_str(), json, json ? "application/json" : nullptr, access, body);
        if (code == 401 && attempt == 0) {
            access[0] = 0;
            continue;
        }
        return code;
    }
    return 401;
}

// --- The player -----------------------------------------------------------------------------

// What Spotify last said, and what the UI was last told.
struct Player {
    bool ok = false, playing = false;
    std::string err, hint, id, title, artist, album, device, art_url;
    int32_t dur = 0, pos = 0;
    uint32_t pos_at = 0;   // millis() when pos was the position
    int32_t position(uint32_t now) const {
        const int32_t p = playing ? pos + (int32_t)(now - pos_at) : pos;
        return dur > 0 ? std::min(p, dur) : p;
    }
} player, told;
bool toldAny = false;
uint32_t nextPoll = 0, backoffUntil = 0;
std::string lyricsFor, coverFor;   // the track whose lyrics, the URL whose cover, went to the UI

uint32_t artId(const std::string &url) {   // FNV-1a, never 0 (0 is "no cover")
    if (url.empty()) return 0;
    uint32_t h = 2166136261u;
    for (unsigned char c : url) h = (h ^ c) * 16777619u;
    return h ? h : 1;
}

// The sp message, when the UI should hear it: on any change but the position, or when the position
// is more than SEEK_MS from where the UI's own clock puts it (a seek on the phone).
constexpr int32_t SEEK_MS = 1000;
void tell(bool force = false) {
    const uint32_t now = millis();
    const Player &p = player;
    bool send = force || !toldAny || p.ok != told.ok || p.playing != told.playing || p.err != told.err || p.hint != told.hint ||
                p.id != told.id || p.title != told.title || p.artist != told.artist || p.album != told.album || p.device != told.device ||
                p.dur != told.dur || p.art_url != told.art_url;
    if (!send && p.ok && std::abs(p.position(now) - told.position(now)) > SEEK_MS) send = true;
    if (!send) return;
    told = p, toldAny = true;
    locked([&] {
        copyStr(st.track, sizeof st.track, p.ok ? p.title.c_str() : "");
        st.playing = p.ok && p.playing;
    });
    JsonDocument doc;
    doc["t"] = "sp";
    doc["ok"] = p.ok;
    doc["err"] = p.err;
    doc["hint"] = p.hint;
    doc["id"] = p.id;
    doc["title"] = p.title;
    doc["artist"] = p.artist;
    doc["album"] = p.album;
    doc["device"] = p.device;
    doc["dur"] = p.dur;
    doc["pos"] = p.ok ? p.position(now) : 0;
    doc["playing"] = p.ok && p.playing;
    doc["art"] = p.ok ? artId(p.art_url) : 0;
    Msg *m = new Msg{Msg::Sp};
    serializeJson(doc, m->data);
    post(m);
}

void nothing(const char *err, const char *hint) {
    player.ok = player.playing = false;
    player.err = err, player.hint = hint;
    player.id.clear(), player.title.clear(), player.artist.clear(), player.album.clear(), player.device.clear(), player.art_url.clear();
    player.dur = player.pos = 0;
    tell();
}

// The owner of a Spotify app in Development Mode needs Premium (Spotify's rule since 2026); without
// it every call is refused with 403 and this text.
bool ownerNeedsPremium(int code) { return code == 403 && strcasestr(body.str(), "premium subscription required for the owner"); }

void explain(int code, const char *what) {
    const char *msg = body.str();
    if (ownerNeedsPremium(code)) note("Spotify refuses this app: its owner's account needs Premium");
    else if (code == 404 || strstr(msg, "NO_ACTIVE_DEVICE")) note("Open Spotify on a phone or computer and play something");
    else if (code == 403 || strstr(msg, "PREMIUM_REQUIRED")) note("Spotify Premium is needed to control playback");
    else if (code == 429) note("Spotify asked us to slow down");
    else if (code == -2) note("Not logged in to Spotify");
    else if (code < 0) note("Spotify unreachable");
    else {
        char b[96];
        snprintf(b, sizeof b, "%s failed (HTTP %d)", what, code);
        note(b);
    }
    static int lastCode = 0;
    static uint32_t lastAt = 0;
    if (code >= 400 && (code != lastCode || millis() - lastAt > 600000)) {   // once, then every 10 min while it lasts
        lastCode = code, lastAt = millis();
        logf("net: %s -> %d %.200s", what, code, msg);
    }
}

// Spotify answers 429 when the app sends too much, with a Retry-After that can be many minutes.
// Wait briefly instead and longer each time it refuses again (15 s, 30 s, ... at most 5 min).
int refusals = 0;
void throttle(int code) {
    if (code != 429) {
        if (code > 0) refusals = 0;
        return;
    }
    const uint32_t cap = std::min<uint32_t>(15u << std::min(refusals, 5), 300);
    const uint32_t wait = std::max<uint32_t>(5, std::min<uint32_t>(retryAfterS ? retryAfterS : 5, cap));
    refusals++;
    backoffUntil = millis() + wait * 1000;
    logf("net: Spotify asked to wait %u s, waiting %u s", (unsigned)retryAfterS, (unsigned)wait);
}

std::string pickImage(JsonArrayConst images) {   // the largest up to 640 px: the JPEG engine's limit
    int best = -1, bestW = 0, i = 0;
    for (JsonObjectConst im : images) {
        const int w = im["width"] | 0;
        if (w <= 640 && (best < 0 || w > bestW)) best = i, bestW = w;
        i++;
    }
    return best >= 0 ? std::string(images[best]["url"] | "") : std::string();
}

void poll() {
    const uint32_t t0 = millis();
    const int code = api("GET", "/me/player?additional_types=episode");
    const uint32_t t1 = millis();
    throttle(code);
    if (code == 204 || (code == 200 && body.len == 0)) return nothing("Nothing playing", "Play something on Spotify: a phone, a computer or a speaker");
    if (code == -2) return nothing("Not logged in", "Open the setup page to log in");
    if (code != 200) {
        if (code != 429) explain(code, "Now playing");
        if (ownerNeedsPremium(code)) {   // not going to change soon: say so, and ask once a minute
            nothing("Spotify Premium needed", "Spotify only answers apps whose owner has Premium");
            nextPoll = millis() + 60000;
        } else if (code <= 0 && !player.ok) {
            nothing("Spotify unreachable", "Trying again");
        }
        return;
    }
    JsonDocument filter;
    filter["is_playing"] = true;
    filter["progress_ms"] = true;
    filter["device"]["name"] = true;
    JsonObject item = filter["item"].to<JsonObject>();
    for (const char *k : {"id", "uri", "name", "duration_ms"}) item[k] = true;
    item["artists"][0]["name"] = true;
    item["album"]["name"] = true;
    item["album"]["images"][0]["url"] = true;
    item["album"]["images"][0]["width"] = true;
    item["show"]["name"] = true;   // podcast episodes
    item["show"]["publisher"] = true;
    item["images"][0]["url"] = true;
    item["images"][0]["width"] = true;
    JsonDocument doc(&psramAlloc);
    if (deserializeJson(doc, body.str(), DeserializationOption::Filter(filter))) return;
    JsonObjectConst o = doc["item"];
    if (o.isNull()) return nothing("Nothing playing", "Play something on Spotify: a phone, a computer or a speaker");
    Player p;
    p.ok = true;
    p.playing = doc["is_playing"] | false;
    p.device = doc["device"]["name"] | "";
    p.id = o["uri"] | (o["id"] | "");
    p.title = o["name"] | "";
    p.dur = o["duration_ms"] | 0;
    for (JsonObjectConst a : o["artists"].as<JsonArrayConst>()) {
        if (!p.artist.empty()) p.artist += ", ";
        p.artist += a["name"] | "";
    }
    if (!o["album"].isNull()) {
        p.album = o["album"]["name"] | "";
        p.art_url = pickImage(o["album"]["images"]);
    } else if (!o["show"].isNull()) {
        p.album = o["show"]["name"] | "";
        if (p.artist.empty()) p.artist = o["show"]["publisher"] | "";
        p.art_url = pickImage(o["images"]);
    }
    // The position as of halfway through the request: the closest guess at when Spotify read it.
    p.pos = doc["progress_ms"] | 0;
    p.pos_at = t0 + (t1 - t0) / 2;
    player = p;
    tell();
}

void fetchCover() {
    if (!player.ok || player.art_url == coverFor) return;
    coverFor = player.art_url;
    if (coverFor.empty()) return;
    Buf img;
    const int code = https("GET", coverFor.c_str(), nullptr, nullptr, nullptr, img, 10000);
    if (code == 200 && img.len) {
        Msg *m = new Msg{Msg::Art};
        m->id = artId(coverFor);
        m->data.assign((const char *)img.data, img.len);
        post(m);
    } else {
        logf("net: cover %d for %s", code, coverFor.c_str());
    }
    img.release();
}

void fetchLyrics() {
    if (!player.ok || player.id == lyricsFor) return;
    lyricsFor = player.id;
    const uint32_t t0 = millis();
    lrclib::Track t{player.artist, player.title, player.album, player.dur};
    auto get = [](const std::string &url, lrclib::Answer &a) {
        const int code = https("GET", url.c_str(), nullptr, nullptr, nullptr, body, 12000);
        a.status = code > 0 ? code : 0;
        a.body.clear();
        if (code >= 200 && code < 300) a.body.assign(body.str(), body.len);
    };
    const lrclib::Lyrics l = lrclib::fetch(t, get, &psramAlloc);
    Msg *m = new Msg{Msg::Lyr};
    m->data = lrclib::lyr_message(lyricsFor, l, t.dur_ms);
    logf("net: lyrics for \"%s\": %s%s, %u lines, %u bytes, %lu ms", t.title.c_str(), l.state.c_str(), l.words ? " (word times)" : "",
         (unsigned)l.lines.size(), (unsigned)m->data.size(), (unsigned long)(millis() - t0));
    post(m);
}

void runCommand(const CmdMsg &m) {
    int code = 0;
    const char *what = "Command";
    if (!strcmp(m.cmd, "playpause")) {
        const bool playing = player.playing;
        what = playing ? "Pause" : "Play";
        code = api("PUT", playing ? "/me/player/pause" : "/me/player/play");
        if (code >= 200 && code < 300) {   // show it at once; the next poll confirms
            player.pos = player.position(millis());
            player.pos_at = millis();
            player.playing = !playing;
            tell();
        }
    } else if (!strcmp(m.cmd, "next") || !strcmp(m.cmd, "prev")) {
        what = m.cmd[0] == 'n' ? "Next" : "Previous";
        code = api("POST", m.cmd[0] == 'n' ? "/me/player/next" : "/me/player/previous");
    } else if (!strcmp(m.cmd, "seek")) {
        what = "Seek";
        char path[64];
        snprintf(path, sizeof path, "/me/player/seek?position_ms=%d", std::max(0, m.ms));
        code = api("PUT", path);
        if (code >= 200 && code < 300) {
            player.pos = std::max(0, m.ms);
            player.pos_at = millis();
            tell(true);
        }
    } else {
        return;
    }
    throttle(code);
    if (code < 200 || code >= 300) explain(code, what);
    nextPoll = millis() + 350;   // let Spotify settle, then look
}

// --- Setup page -------------------------------------------------------------------------------

WebServer *web;
DNSServer *dns;
bool apMode = false;
String networks;   // <option>s for the Wi-Fi form

String html(const char *s) {
    String o;
    for (; *s; s++) {
        switch (*s) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o += *s;
        }
    }
    return o;
}

const char kHead[] = R"(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Tab5 Spotify</title>
<style>body{font:16px system-ui,sans-serif;background:#121212;color:#fff;margin:0;padding:20px}
main{max-width:460px;margin:auto}h1{font-size:24px;margin:0 0 4px}h2{font-size:18px;margin:28px 0 8px}
p,li{color:#b3b3b3;line-height:1.45}ol{padding-left:20px}code{background:#282828;padding:2px 6px;border-radius:6px;color:#fff;font-size:14px;overflow-wrap:anywhere}
label{display:block;font-weight:600;margin:14px 0 6px}input,textarea{width:100%;box-sizing:border-box;font:inherit;
padding:11px 12px;border:1px solid #3e3e3e;border-radius:10px;background:#1f1f1f;color:#fff}
button,.btn{display:block;text-align:center;text-decoration:none;margin-top:16px;width:100%;box-sizing:border-box;font:inherit;font-weight:700;
padding:13px;border:0;border-radius:999px;background:#1ed760;color:#000}.ghost{background:#282828;color:#fff}
.ok{color:#1ed760}.warn{background:#3a2a00;color:#ffcf66;padding:10px 12px;border-radius:10px}
.card{background:#1a1a1a;border-radius:14px;padding:4px 16px 16px;margin-top:16px}</style></head><body><main>)";

void sendPage(const String &banner = "") {
    String p = kHead;
    p += "<h1>Tab5 Spotify</h1>";
    const bool online = !apMode && WiFi.status() == WL_CONNECTED;
    p += "<p>Wi-Fi: ";
    p += online ? "<span class=ok>" + html(cfg.ssid[0] ? cfg.ssid : WiFi.SSID().c_str()) + "</span> (" + WiFi.localIP().toString() + ")"
                : String("not connected");
    p += "<br>Spotify: ";
    p += cfg.refresh[0] ? "<span class=ok>logged in</span>" : String("not logged in");
    p += "</p>";
    if (banner.length()) p += "<p class=warn>" + banner + "</p>";

    if (!apMode) {
        p += "<div class=card><h2>1. Your Spotify app</h2><ol>"
             "<li>Open <a style='color:#1ed760' href='https://developer.spotify.com/dashboard' target=_blank>developer.spotify.com/dashboard</a> "
             "and create an app (any name). Tick <b>Web API</b>.</li>"
             "<li>Add this Redirect URI exactly:<br><code>http://127.0.0.1:8888/callback</code></li>"
             "<li>Copy its <b>Client ID</b> here.</li></ol>"
             "<form method=post action=/client><input name=id placeholder='Client ID' autocomplete=off value=\"";
        p += html(cfg.clientId);
        p += "\"><button class=ghost>Save Client ID</button></form></div>";
        if (cfg.clientId[0]) {
            p += "<div class=card><h2>2. Log in</h2><a class=btn href=/login target=_blank>Log in with Spotify</a>"
                 "<p>After you agree, the new tab ends on a page that won't load (it points at <code>127.0.0.1</code>). "
                 "That's expected: copy that tab's whole address and paste it here.</p>"
                 "<form method=post action=/code><textarea name=url rows=3 placeholder='http://127.0.0.1:8888/callback?code=...'></textarea>"
                 "<button>Finish login</button></form></div>";
        }
    }
    p += "<div class=card><h2>";
    p += apMode ? "Wi-Fi" : "Change Wi-Fi";
    p += "</h2><form method=post action=/wifi><label>Network</label><input name=ssid list=nets autocomplete=off required value=\"";
    p += html(cfg.ssid[0] ? cfg.ssid : SEED_WIFI_SSID);
    p += "\"><datalist id=nets>" + networks + "</datalist><label>Password</label><input name=pass type=password>"
         "<button>Save and connect</button></form></div>";
    if (!apMode) {
        p += "<form method=post action=/demo><button class=ghost>";
        p += demo ? "Stop the demo" : "Try the demo (made-up songs)";
        p += "</button></form>";
        if (cfg.refresh[0]) p += "<form method=post action=/logout><button class=ghost>Log out of Spotify</button></form>";
    }
    p += "<p style='margin-top:28px;font-size:13px'>Lyrics come from LRCLIB (lrclib.net). Spotify allows 5 users per developer app; "
         "each person can make their own app in a minute.</p></main></body></html>";
    web->send(200, "text/html", p);
}

void startWeb() {
    if (web) return;
    web = new WebServer(80);
    web->on("/", HTTP_GET, [] { sendPage(); });
    web->on("/client", HTTP_POST, [] {
        String id = web->arg("id");
        id.trim();
        set_client_id(id.c_str());
        sendPage(cfg.clientId[0] ? "Client ID saved. Now log in." : "Client ID cleared.");
    });
    web->on("/login", HTTP_GET, [] {
        if (!cfg.clientId[0]) return sendPage("Save a Client ID first.");
        web->sendHeader("Location", authorizeUrl(), true);
        web->send(302, "text/plain", "");
    });
    web->on("/code", HTTP_POST, [] {
        String u = web->arg("url");
        u.trim();
        String code = u, state;
        const int c = u.indexOf("code=");
        if (c >= 0) {
            code = u.substring(c + 5);
            const int amp = code.indexOf('&');
            if (amp >= 0) code = code.substring(0, amp);
            const int s = u.indexOf("state=");
            if (s >= 0) {
                state = u.substring(s + 6);
                const int a2 = state.indexOf('&');
                if (a2 >= 0) state = state.substring(0, a2);
            }
        } else if (u.indexOf("error=") >= 0) {
            return sendPage("Spotify did not allow the login: " + html(u.c_str()));
        }
        if (state.length() && state != cfg.state) return sendPage("That address is from an older login. Press Log in again.");
        String error;
        if (code.length() < 20 || !exchangeCode(code.c_str(), &error))
            return sendPage(html((error.length() ? error : String("That doesn't look like the login address.")).c_str()));
        nextPoll = 0;
        note("Logged in to Spotify");
        setPhase(Phase::Online);
        sendPage("Logged in. The Tab5 shows what you play now.");
    });
    web->on("/wifi", HTTP_POST, [] {
        copyStr(cfg.ssid, sizeof cfg.ssid, web->arg("ssid").c_str());
        copyStr(cfg.pass, sizeof cfg.pass, web->arg("pass").c_str());
        saveSetting("ssid", cfg.ssid);
        saveSetting("pass", cfg.pass);
        String p = kHead;
        p += "<h1>Saved</h1><p>The Tab5 is joining <b>" + html(cfg.ssid) +
             "</b>. Once it shows a QR code, open the address it shows to log in to Spotify.</p></main></body></html>";
        web->send(200, "text/html", p);
        wantRejoin = true;
    });
    web->on("/demo", HTTP_POST, [] {
        set_demo(!demo);
        web->sendHeader("Location", "/", true);
        web->send(303, "text/plain", "");
    });
    web->on("/logout", HTTP_POST, [] {
        logout();
        web->sendHeader("Location", "/", true);
        web->send(303, "text/plain", "");
    });
    web->onNotFound([] {   // captive-portal probes and anything else: to the page
        web->sendHeader("Location", String("http://") + (apMode ? WiFi.softAPIP() : WiFi.localIP()).toString() + "/", true);
        web->send(302, "text/plain", "");
    });
    web->begin();
}

void serviceWeb() {
    if (dns) dns->processNextRequest();
    if (web) web->handleClient();
}

// --- Wi-Fi ------------------------------------------------------------------------------------

void scanNetworks() {
    const int n = WiFi.scanNetworks();
    networks = "";
    for (int i = 0; i < n; i++) {
        const String s = WiFi.SSID(i);
        if (s.length() && networks.indexOf(">" + html(s.c_str()) + "<") < 0) networks += "<option>" + html(s.c_str()) + "</option>";
    }
    WiFi.scanDelete();
}

bool joinOne(const char *ssid, const char *pass) {
    locked([&] {
        st.phase = Phase::Joining;
        copyStr(st.ssid, sizeof st.ssid, ssid);
    });
    logf("net: joining %s", ssid);
    WiFi.begin(ssid, pass);
    const uint32_t t0 = millis();
    while (millis() - t0 < 15000) {
        if (WiFi.status() == WL_CONNECTED) {
            logf("net: joined %s as %s in %lu ms", ssid, WiFi.localIP().toString().c_str(), (unsigned long)(millis() - t0));
            locked([&] { copyStr(st.ip, sizeof st.ip, WiFi.localIP().toString().c_str()); });
            WiFi.setAutoReconnect(true);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    WiFi.disconnect(false, false);
    return false;
}

// The saved network first, then the build's defaults, each only if the scan sees it.
bool joinAny() {
    if (!cfg.ssid[0] && !SEED_WIFI_SSID[0] && !SEED_WIFI2_SSID[0]) return false;   // nothing to join: straight to setup
    WiFi.mode(WIFI_STA);
    setPhase(Phase::Joining);
    scanNetworks();
    const char *cands[3][2] = {{cfg.ssid, cfg.pass}, {SEED_WIFI_SSID, SEED_WIFI_PASSWORD}, {SEED_WIFI2_SSID, SEED_WIFI2_PASSWORD}};
    for (auto &c : cands) {
        if (!c[0][0] || networks.indexOf(">" + html(c[0]) + "<") < 0) continue;
        if (joinOne(c[0], c[1])) return true;
    }
    return false;
}

// The setup hotspot, until Wi-Fi settings are saved or (no phone joined) 3 minutes pass.
void hotspot() {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BASE);   // the chip's own address: the same name every boot
    char ap[33];
    static char pw[12] = "";   // one password per boot, so a QR code scanned earlier still works
    snprintf(ap, sizeof ap, "Tab5-Spotify-%02X%02X", mac[4], mac[5]);
    if (!pw[0]) snprintf(pw, sizeof pw, "%08lu", (unsigned long)(esp_random() % 100000000UL));
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_AP_STA);
    scanNetworks();   // before the hotspot opens: the list is for the page
    if (!WiFi.softAP(ap, pw, 1, 0, 2)) logf("net: the hotspot did not open");
    apMode = true;
    locked([&] {
        st.phase = Phase::Hotspot;
        copyStr(st.ap, sizeof st.ap, ap);
        copyStr(st.ap_pass, sizeof st.ap_pass, pw);
        copyStr(st.ip, sizeof st.ip, WiFi.softAPIP().toString().c_str());
    });
    logf("net: setup hotspot %s at %s", ap, WiFi.softAPIP().toString().c_str());
    dns = new DNSServer();
    dns->start(53, "*", WiFi.softAPIP());
    startWeb();
    const uint32_t t0 = millis();
    uint32_t lastClient = millis(), lastCheck = 0;
    wantRejoin = false;
    wantHotspot = false;
    while (!wantRejoin) {
        serviceWeb();
        if (millis() - lastCheck > 2000) {   // an RPC to the C6: not every pass
            lastCheck = millis();
            if (WiFi.softAPgetStationNum()) lastClient = millis();
        }
        if (millis() - lastClient > 180000 && millis() - t0 > 180000) break;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    const uint32_t t1 = millis();
    while (millis() - t1 < 1200) serviceWeb(), vTaskDelay(pdMS_TO_TICKS(5));   // let the "Saved" page reach the phone
    dns->stop();
    delete dns;
    dns = nullptr;
    WiFi.softAPdisconnect(true);
    apMode = false;
    wantRejoin = false;
}

// --- Pretend (console) ----------------------------------------------------------------------
// "artist|title|album|duration ms|cover URL": the task acts as if Spotify said that track is playing
// from the start (cover, LRCLIB lyrics, the player page), without asking Spotify. "off" goes back.
// For trying the device's half without a Spotify app (or Premium).

SemaphoreHandle_t pretendLock;
std::string pretendSpec;
volatile bool wantPretend = false;
bool pretending = false;

void startPretending() {
    xSemaphoreTake(pretendLock, portMAX_DELAY);
    const std::string spec = pretendSpec;
    xSemaphoreGive(pretendLock);
    std::vector<std::string> f;
    for (size_t a = 0;;) {
        const size_t b = spec.find('|', a);
        f.push_back(spec.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    if (spec == "off" || f.size() < 4) {
        pretending = false;
        toldAny = false;
        lyricsFor.clear(), coverFor.clear();
        nextPoll = 0;
        logf("net: pretend off");
        return;
    }
    Player p;
    p.ok = p.playing = true;
    p.artist = f[0], p.title = f[1], p.album = f[2], p.dur = atoi(f[3].c_str());
    p.art_url = f.size() > 4 ? f[4] : "";
    p.device = "Console";
    p.id = "pretend:" + std::to_string(artId(p.artist + "|" + p.title));
    p.pos = 0, p.pos_at = millis();
    player = p;
    pretending = true;
    logf("net: pretending \"%s\" by %s (%d ms)", p.title.c_str(), p.artist.c_str(), (int)p.dur);
    tell();
}

// --- Task -------------------------------------------------------------------------------------

void loggedOut() {
    cfg.refresh[0] = access[0] = 0;
    saveSetting("refresh", "");
    lyricsFor.clear(), coverFor.clear();
    nothing("Not logged in", "Open the setup page to log in");
}

void task(void *) {
#if TAB5_DUMMY   // the dummy build: no Wi-Fi and no Spotify, only the demo's one song
    demo = true;
    locked([&] { st.demo = true, st.phase = Phase::Online; });
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
#endif
    loadSettings();
    {
        Preferences p;
        p.begin("spotify", true);
        demo = p.getBool("demo", false);   // the demo stays on across resets until turned off
        p.end();
    }
    locked([&] { st.demo = demo; });
    tls = new DeadlineClient();
    tls->useBuiltinCACertBundle();
    for (;;) {
        serviceWeb();
        if (wantLogout) {
            wantLogout = false;
            loggedOut();
        }
        if (wantHotspot) hotspot();
        if (WiFi.status() != WL_CONNECTED || wantRejoin) {
            wantRejoin = false;
            if (!joinAny()) {
                hotspot();
                continue;
            }
            startWeb();
        }
        const Phase want = demo ? Phase::Online : !cfg.clientId[0] ? Phase::NeedClientId : !cfg.refresh[0] ? Phase::NeedLogin : Phase::Online;
        if (st.phase != want || st.demo != demo) locked([&] { st.phase = want, st.demo = demo; });

        if (wantPretend) {
            wantPretend = false;
            startPretending();
        }
        CmdMsg m;
        if (pretending) {   // a track from the console instead of Spotify: covers and lyrics as usual
            xQueueReceive(cmdQ, &m, 0);
            fetchCover();
            serviceWeb();
            fetchLyrics();
        } else if (demo || !cfg.refresh[0]) {
            xQueueReceive(cmdQ, &m, 0);   // the demo's commands are the UI's own; logged out there's no one to tell
        } else if ((int32_t)(millis() - backoffUntil) < 0) {
            // Spotify asked us to wait
        } else {
            if (xQueueReceive(cmdQ, &m, 0) == pdTRUE) runCommand(m);
            if ((int32_t)(millis() - nextPoll) >= 0) {
                poll();
                // Between polls the UI counts the position itself: every 2.5 s while playing finds a
                // skip or a seek on the phone soon enough, plus one just after the song should end.
                const uint32_t left = player.ok && player.dur ? (uint32_t)std::max<int32_t>(0, player.dur - player.position(millis())) : 0;
                const uint32_t want = millis() + (player.playing ? std::max<uint32_t>(800, std::min<uint32_t>(2500, left + 400)) : player.ok ? 4000 : 6000);
                if ((int32_t)(want - nextPoll) > 0) nextPoll = want;   // poll() may have asked for longer
            }
            fetchCover();
            serviceWeb();
            fetchLyrics();
        }
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

}  // namespace

void prepare() {
    if (lock) return;
    lock = xSemaphoreCreateMutex();
    pretendLock = xSemaphoreCreateMutex();
    outQ = xQueueCreate(16, sizeof(Msg *));
    cmdQ = xQueueCreate(6, sizeof(CmdMsg));
}

void begin() {
    prepare();
    xTaskCreatePinnedToCore(task, "net", 16384, nullptr, 3, nullptr, 0);
}

void status(Status &out) {
    xSemaphoreTake(lock, portMAX_DELAY);
    out = st;
    xSemaphoreGive(lock);
}

Msg *take() {
    Msg *m = nullptr;
    return xQueueReceive(outQ, &m, 0) == pdTRUE ? m : nullptr;
}

void command(const char *cmd, int ms) {
    CmdMsg m;
    copyStr(m.cmd, sizeof m.cmd, cmd);
    m.ms = ms;
    xQueueSend(cmdQ, &m, 0);
}

void set_wifi(const char *ssid, const char *pass) {
    copyStr(cfg.ssid, sizeof cfg.ssid, ssid);
    copyStr(cfg.pass, sizeof cfg.pass, pass);
    saveSetting("ssid", cfg.ssid);
    saveSetting("pass", cfg.pass);
    wantRejoin = true;
}

void set_client_id(const char *id) {
    const bool changed = strcmp(id, cfg.clientId) != 0;
    copyStr(cfg.clientId, sizeof cfg.clientId, id);
    saveSetting("client", cfg.clientId);
    if (changed && cfg.refresh[0]) wantLogout = true;   // a login belongs to the app it was made with
}

void logout() { wantLogout = true; }

void set_demo(bool on) {
    demo = on;
    locked([&] { st.demo = on; });
    Preferences p;
    p.begin("spotify", false);
    p.putBool("demo", on);
    p.end();
    if (!on) {   // back to Spotify: tell the UI what plays there
        toldAny = false;
        lyricsFor.clear(), coverFor.clear();
        nextPoll = 0;
    }
}

void open_hotspot() { wantHotspot = true; }

void pretend(const char *spec) {
    xSemaphoreTake(pretendLock, portMAX_DELAY);
    pretendSpec = spec;
    xSemaphoreGive(pretendLock);
    wantPretend = true;
}

void forget_all() {
    Preferences p;
    p.begin("spotify", false);
    p.clear();
    p.end();
    WiFi.disconnect(true, true);   // also the Wi-Fi driver's own saved network
    logf("net: settings erased, restarting");
    delay(200);
    ESP.restart();
}

void print_status() {
    Status s;
    status(s);
    static const char *const kPhase[] = {"starting", "joining", "hotspot", "need-client-id", "need-login", "online"};
    logf("net: %s, wifi %s %s, client id %s, refresh token %s, demo %s, note \"%s\"", kPhase[(int)s.phase], s.ssid, s.ip,
         cfg.clientId[0] ? "set" : "none", cfg.refresh[0] ? "set" : "none", s.demo ? "on" : "off", s.note);
    logf("net: spotify %s \"%s\"; internal heap %u (largest %u), psram %u", s.track[0] ? (s.playing ? "playing" : "paused") : "idle", s.track,
         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

}  // namespace net
