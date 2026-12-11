// Host tests for lib/lrclib: each case is LRCLIB's recorded answers for one song and the lyr
// message the reference implementation (the Tab5 deck's Mac companion, TypeScript) made from them.
// The port has to ask LRCLIB the same questions and give the same message, byte for byte.
//   pio run -e test && .pio/build/test/program [fixture_dir ...]
// With no arguments it runs tests/lrclib (made-up lyrics). A case file:
//   {"id": ..., "query": {"artist","title","album","dur"},
//    "responses": {"/api/get?k=v&...": {"status": 200, "json": ...} | null}, "expected": {...}}
// responses are keyed by path and the decoded parameters, sorted; null is a request that got no
// answer.
#include <ArduinoJson.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "lrclib.h"

namespace fs = std::filesystem;

static std::string decode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2]))
            o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16), i += 2;
        else o += s[i];
    }
    return o;
}

// The recorder's key(): the path, then "k=v" pairs (decoded) in sorted order.
static std::string key(const std::string &url) {
    const std::string host = "https://lrclib.net";
    std::string rest = url.compare(0, host.size(), host) == 0 ? url.substr(host.size()) : url;
    const size_t q = rest.find('?');
    const std::string path = rest.substr(0, q);
    std::vector<std::string> pairs;
    if (q != std::string::npos) {
        std::stringstream ss(rest.substr(q + 1));
        for (std::string kv; std::getline(ss, kv, '&');) {
            const size_t e = kv.find('=');
            pairs.push_back(decode(kv.substr(0, e)) + "=" + (e == std::string::npos ? "" : decode(kv.substr(e + 1))));
        }
    }
    std::sort(pairs.begin(), pairs.end());
    std::string k = path + "?";
    for (size_t i = 0; i < pairs.size(); i++) k += (i ? "&" : "") + pairs[i];
    return k;
}

static bool run_case(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    JsonDocument doc;
    if (deserializeJson(doc, text)) { printf("FAIL %s: not JSON\n", file.filename().c_str()); return false; }
    JsonObjectConst q = doc["query"], responses = doc["responses"];
    lrclib::Track t{q["artist"].as<std::string>(), q["title"].as<std::string>(), q["album"].as<std::string>(), q["dur"].as<int32_t>()};

    std::vector<std::string> asked, missing;
    auto get = [&](const std::string &url, lrclib::Answer &out) {
        const std::string k = key(url);
        asked.push_back(k);
        out = lrclib::Answer();
        JsonVariantConst r = responses[k];
        if (!responses[k].isUnbound() && r.isNull()) return;   // recorded as no answer
        if (r.isUnbound() || !r.is<JsonObjectConst>()) { missing.push_back(k); return; }
        out.status = r["status"] | 0;
        if (out.status >= 200 && out.status < 300) serializeJson(r["json"], out.body);
    };
    const lrclib::Lyrics l = lrclib::fetch(t, get);
    const std::string got = lrclib::lyr_message(doc["id"].as<std::string>(), l, t.dur_ms);
    std::string want;
    serializeJson(doc["expected"], want);

    std::set<std::string> recorded;
    for (JsonPairConst p : responses) recorded.insert(p.key().c_str());
    const std::set<std::string> asked_set(asked.begin(), asked.end());
    bool ok = got == want && missing.empty() && asked_set == recorded && asked.size() == recorded.size();
    printf("%s %-16s %-12s words=%d lines=%zu bytes=%zu requests=%zu\n", ok ? "PASS" : "FAIL", file.stem().c_str(), l.state.c_str(),
           l.words, l.lines.size(), got.size(), asked.size());
    if (!ok) {
        for (auto &k : missing) printf("  asked, not recorded: %s\n", k.c_str());
        for (auto &k : recorded) if (!asked_set.count(k)) printf("  recorded, not asked: %s\n", k.c_str());
        if (got != want) {
            size_t i = 0;
            while (i < got.size() && i < want.size() && got[i] == want[i]) i++;
            const size_t from = i > 80 ? i - 80 : 0;
            printf("  differs at byte %zu (got %zu bytes, want %zu)\n  got:  ...%s\n  want: ...%s\n", i, got.size(), want.size(),
                   got.substr(from, 200).c_str(), want.substr(from, 200).c_str());
        }
    }
    return ok;
}

// The pieces whose JavaScript behaviour the cases might not reach.
static bool units() {
    int bad = 0;
    auto eq = [&](const std::string &what, const std::string &got, const std::string &want) {
        if (got != want) printf("FAIL unit %s: got [%s] want [%s]\n", what.c_str(), got.c_str(), want.c_str()), bad++;
    };
    eq("tidy", lrclib::tidy("\xE3\x80\x80 a\t\tb\xC2\xA0 c \xEF\xBB\xBF"), "a b c");
    eq("url_encode", lrclib::url_encode("Ros\xC3\xA9 & A*-._~ (x)/"), "Ros%C3%A9+%26+A*-._%7E+%28x%29%2F");
    eq("json_string", lrclib::json_string("a\"b\\c\x01\n\xE2\x80\xA8"), "\"a\\\"b\\\\c\\u0001\\n\xE2\x80\xA8\"");
    eq("clean_title", lrclib::clean_title("Song (feat. X) - Live [Edit]"), "Song");
    eq("clean_title start", lrclib::clean_title(" - Intro"), " - Intro");
    eq("first_artist", lrclib::first_artist("A, B, C"), "A");
    eq("syllables", std::to_string(lrclib::syllables("beautiful")) + std::to_string(lrclib::syllables("rhythm")) +
                        std::to_string(lrclib::syllables("caf\xC3\xA9")) + std::to_string(lrclib::syllables("\xEB\x8F\x99")),
       "3121");
    eq("yaml single", lrclib::yaml_scalar("'It''s here' # c"), "It's here");
    eq("yaml plain", lrclib::yaml_scalar("plain words  \r"), "plain words");
    if (!bad) printf("PASS units\n");
    return !bad;
}

int main(int argc, char **argv) {
    std::vector<fs::path> dirs;
    for (int i = 1; i < argc; i++) dirs.emplace_back(argv[i]);
    if (dirs.empty()) dirs.emplace_back("tests/lrclib");
    int pass = 0, fail = 0;
    if (units()) pass++; else fail++;
    for (auto &d : dirs) {
        std::vector<fs::path> files;
        for (auto &e : fs::directory_iterator(d))
            if (e.path().extension() == ".json") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        if (files.empty()) { printf("FAIL %s: no cases\n", d.c_str()); fail++; }
        for (auto &f : files) (run_case(f) ? pass : fail)++;
    }
    printf("%d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
