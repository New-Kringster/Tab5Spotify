# Tab5 Spotify

![The Tab5 on its stand with a lyric filling the screen, next to a grid of the seven lyric styles](blog/assets/thumbnail.jpg)

Spotify's Now Playing and word-by-word synced lyrics on an M5Stack **Tab5** (ESP32-P4, 5-inch
1280x720 touch screen, Wi-Fi through its ESP32-C6). It talks to Spotify directly over Wi-Fi, so
no server or computer is needed once it's set up. The [blog post](blog/README.md) shows it in
use and walks through the setup with screenshots.

| Screen | What it shows | Touch |
|---|---|---|
| Player | cover, title, artist, the next two lyric lines, progress, the background in the cover's colour | play/pause, previous, next, tap the bar to seek, **Lyrics**, the gear for settings |
| Lyrics | the song's lyrics full screen, each word lighting up as it's sung, in one of seven styles (Classic, Bloom, Paper, Brutal, Soft, Marker, Mix) | tap for the next style, the arrow to close |
| Settings | a QR code for the setup page, the demo switch | **Back** |

Each song gets its own lyric style until you tap one you like, which then stays for the songs
after it. Titles and lyrics in Korean and Japanese display as well as Latin ones.

## Set up (once)

1. **Install** the firmware: open [Flashdeck](https://flashdeck.shebang.pro) in Chrome or Edge,
   pick *Tab5 Spotify* and press **Install** (or build it yourself, below). With no Wi-Fi saved it
   opens a hotspot `Tab5-Spotify-XXXX` and shows a QR code for it; scan it and pick your Wi-Fi on
   the page that opens.
2. When it's on your Wi-Fi it shows a QR code for `http://<its address>/`. Open that on a phone
   or computer on the same Wi-Fi and follow the page:
   - create an app at [developer.spotify.com/dashboard](https://developer.spotify.com/dashboard)
     (tick *Web API*), add the Redirect URI `http://127.0.0.1:8888/callback`, paste its Client ID;
   - press **Log in with Spotify**, agree, then copy the address of the page that fails to load
     (it points at `127.0.0.1`, that's expected) and paste it back. Done.
3. Play something on Spotify anywhere (phone, computer, speaker). The Tab5 follows it.

The device's setup screen and the page both have **Try the demo** (made-up songs, no login
needed). The page also has **Log out**. Installing from Flashdeck writes the whole flash, so a
reinstall (for a new version, say) starts from step 1 again.

## Sharing it

- Anyone with a Tab5 can flash the same build, because there are no keys in it. Wi-Fi and the
  Spotify login are entered on the phone page and stay on the device.
- Spotify's rules for personal (Development Mode) apps, as of 2026: the app's owner needs
  **Premium**, and an app can have at most **5 users** (add them under *User Management* in the
  dashboard). When the owner has no Premium, Spotify refuses every request and the Tab5 shows
  "Spotify Premium needed". Either add friends to your app (up to 5) or have each person create
  their own app; it takes a minute and the page walks them through it.
- Controlling playback (play, pause, skip, seek) needs Premium for the person logged in as well.
- Lyrics come from [LRCLIB](https://lrclib.net), a free open lyrics database, because Spotify's
  own lyrics aren't available through its public API. Songs LRCLIB doesn't have show "No lyrics for this song".

## Build and flash

PlatformIO (pioarduino `55.03.312-1`, Arduino-ESP32 3.3, LVGL 9.4, M5Unified 0.3.0, ArduinoJson 7).

```sh
pio run -e tab5                  # build
tools/ship.sh                    # build here, flash a Tab5 plugged into this or another machine (SSH)
tools/serial.sh 20               # 20 s of serial output, without resetting the board
tools/shot.sh out.png "demo on" "wait 3"   # an exact screenshot over serial, after console commands
pio run -e test && .pio/build/test/program # host tests: the LRCLIB port against recorded answers
pio run -e snapshot && .pio/build/snapshot/program out   # every screen rendered on the computer
tools/release.sh                 # the build to share: out/tab5-spotify.bin, written at 0x0
```

The tools read the machine the Tab5 is plugged into and its USB serial number from
`tools/local.env` (git-ignored, copy `tools/local.env.example`). Optional `.env` (git-ignored,
see `.env.example`) gives build-time Wi-Fi and Client ID defaults; anything saved on the phone
page wins. `tools/release.sh` builds without `.env` and stops if any of its values ends up in the
image, so a shared build never carries your Wi-Fi or Client ID.

Serial console (115200): `status`, `shot`, `tap <x> <y>`, `swipe <x0> <y0> <x1> <y1> [ms]`,
`lyrics on|off`, `style <0-6|auto>`, `demo on|off`, `settings`, `wifi <ssid> <password>`,
`clientid <id>`, `logout`, `hotspot`, `forget` (erase everything saved: a fresh device), and
`pretend <artist>|<title>|<album>|<ms>|<cover url>` (or `pretend off`), which plays a song as if
Spotify had reported it, so covers and lyrics can be tried without a Spotify app.

## How it works

- `src/tab5/net.cpp`: one task on core 0 owns the network: Wi-Fi (the saved network, then the
  build's defaults, else the setup hotspot), the setup page, the Spotify login (Authorization
  Code with PKCE; the rotating refresh token is kept in NVS), polling `GET /me/player` (every
  2.5 s while playing, 4 s paused, 6 s with nothing playing), player commands, the cover image
  and LRCLIB. TLS uses the ESP-IDF certificate bundle.
- `lib/lrclib`: LRCLIB's word times when it has them, else line times with each word's start
  estimated from its syllables, else plain lyrics. The host test holds it to the output of the
  TypeScript version it was ported from.
- `src/tab5/main.cpp` and `lib/ui`: the UI task on core 1 decodes covers with the P4's JPEG
  engine, takes the background colour from the cover and draws everything with LVGL 9.4. The
  lyrics cache their word masks in a 10 MB PSRAM region set aside at boot.
- Fonts: Figtree, Inter, Anton, Archivo Black, Fredoka and Permanent Marker for the lyric styles,
  Noto Sans KR/JP (subset) for Korean and Japanese, Lucide for the icons. Their licenses are in
  `assets/fonts`.

## Limits

- Spotify only answers apps whose owner has Premium (above).
- Progressive JPEG covers can't be decoded by the JPEG engine (Spotify's are baseline); a grey
  square shows instead.
- Fonts cover Latin, Korean and Japanese. Other scripts (Thai, Arabic, Chinese characters that
  Japanese doesn't use, ...) show missing glyphs.
