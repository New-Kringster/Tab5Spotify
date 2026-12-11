// The screens before (and beside) the player: starting, joining Wi-Fi, the setup hotspot, logging
// in to Spotify, and settings. Each says what to do next and, where a phone is needed, shows a QR
// code for it: the hotspot's Wi-Fi, or the setup page's address.
#pragma once
#include "lvgl.h"
#include <functional>
#include <string>

namespace ui {

struct SetupView {
    enum Kind { Starting, Joining, Hotspot, Login, Settings } kind = Starting;
    std::string ssid;          // the network joined or being joined
    std::string ip;            // this device's address (the hotspot's in Hotspot)
    std::string ap, ap_pass;   // Hotspot: its name and password
    bool has_client_id = false, logged_in = false, demo = false;
    std::string note;          // something gone wrong lately, or empty
};

struct SetupHooks {
    std::function<void(bool on)> demo;   // the demo button
    std::function<void()> back;          // Settings: back to the player
};

// Fills parent (the whole screen) with the view.
void setup_page(lv_obj_t *parent, const SetupView &v, const SetupHooks &hooks);
// The address the QR code holds, and the caption under it (empty: no code on this view).
std::string setup_qr(const SetupView &v);

}  // namespace ui
