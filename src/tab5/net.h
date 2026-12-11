// The network task (core 0): Wi-Fi, the setup page for a phone, Spotify's Web API and LRCLIB.
// It owns every Wi-Fi call: on the Tab5 each one is an RPC to the ESP32-C6, which takes one caller
// at a time. The UI never touches the network; it takes messages and sends commands.
//
// Messages, in the order they are made:
//   Sp   {"t":"sp","ok","err","hint","id","title","artist","album","device","dur","pos","playing","art"}
//   Art  a cover: id (the art field of the sp that names it) and its JPEG bytes
//   Lyr  {"t":"lyr",...} for the track playing (lib/lrclib)
#pragma once
#include <cstdint>
#include <string>

namespace net {

enum class Phase : uint8_t { Starting, Joining, Hotspot, NeedClientId, NeedLogin, Online };

struct Status {
    Phase phase = Phase::Starting;
    char ssid[33] = "";      // the network joined or being joined
    char ip[16] = "";        // this device's address (the hotspot's while in Hotspot)
    char ap[33] = "", ap_pass[12] = "";   // the setup hotspot
    bool demo = false;
    char track[80] = "";     // what Spotify plays (empty: nothing), for `status`
    bool playing = false;
    char note[96] = "";      // the last thing worth telling ("Spotify login expired: log in again")
    uint32_t note_ms = 0;
    uint32_t version = 0;    // bumped on every change
};

struct Msg {
    enum Kind : uint8_t { Sp, Art, Lyr } kind;
    uint32_t id = 0;         // Art: the cover's id
    std::string data;        // Sp, Lyr: JSON; Art: JPEG
};

void prepare();               // the status lock and the queues: before anything asks (the UI task)
void begin();                 // starts the task (prepare() if not yet)
void status(Status &out);
Msg *take();                 // the next message or null; the caller deletes it

// playpause | next | prev | seek (ms). Ignored in the demo (the UI plays it) and logged out.
void command(const char *cmd, int ms = 0);

// Setup, also on the phone page.
void set_wifi(const char *ssid, const char *pass);
void set_client_id(const char *id);
void logout();
void set_demo(bool on);
void open_hotspot();
// Debug: "artist|title|album|duration ms|cover URL" plays as if Spotify said so (cover and LRCLIB
// lyrics fetched as usual, Spotify not asked); "off" goes back to Spotify.
void pretend(const char *spec);
void forget_all();           // erase Wi-Fi, Client ID, login and demo, then restart
void print_status();

}  // namespace net
