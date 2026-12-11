# Tab5 Spotify: Now Playing and word-synced lyrics on an M5Stack Tab5
[GitHub](https://github.com/New-Kringster/Tab5Spotify) - [Flashdeck](https://flashdeck.shebang.pro/tab5-spotify)

![The Tab5 on its stand with a lyric filling the screen, next to a grid of the seven lyric styles](https://cdn.chiambucket.com/tab5-spotify/thumbnail.jpg)

I wanted a screen on my desk that shows what Spotify is playing and lights up the lyrics word by word as the song goes. Tab5 Spotify does that on an M5Stack Tab5, a small device with a 5-inch touch screen. It talks to Spotify by itself over Wi-Fi, so once it's set up it doesn't need a computer or an app running anywhere, and it follows whatever you're playing, whether that's on your phone, your laptop or a speaker.

## The player

![The Tab5 playing Sweet Boy by Malcolm Todd from a MacBook, with the cover, the title and the two lines of lyrics being sung](https://cdn.chiambucket.com/tab5-spotify/screen-player.png)

The main screen shows the album cover, and beside it the device that's playing, the song title, the artist and a progress bar. The background takes its colour from the cover, so each album gets a look of its own. Just above the progress bar you'll see the line being sung and the one after it in smaller type, which lets you follow along without opening the full lyrics.

The buttons play, pause and skip, and tapping the progress bar jumps to that point in the song. Songs with Korean or Japanese titles and lyrics show properly as well, like the one below.

![The player with a Korean song title over a night-sky cover](https://cdn.chiambucket.com/tab5-spotify/screen-player-2.png)

## The lyrics

When you press **Lyrics**, the song's lyrics fill the whole screen and each word lights up as it's sung. There are seven styles, ranging from a plain scrolling list to big, poster-like type. Each song picks a style of its own until you tap the screen to change it, and once you've found one you like, it stays for the songs after it.

Here are all seven playing Red Flavor by Red Velvet at the same moment.

![All seven lyric styles playing Red Flavor by Red Velvet at the same moment](https://cdn.chiambucket.com/tab5-spotify/lyrics-styles.gif)

These three show the styles up close: Classic with Merry Christmas, Please Don't Call by Bleachers, Brutal with Her by JVKE, and Mix with Moshi Moshi by Nozomi Kitay and GAL D.

![The Classic style with Merry Christmas, Please Don't Call by Bleachers, the line being sung in white](https://cdn.chiambucket.com/tab5-spotify/lyrics-classic.gif)

![The Brutal style with Her by JVKE, big words appearing one by one on changing colours](https://cdn.chiambucket.com/tab5-spotify/lyrics-brutal.gif)

![The Mix style with Moshi Moshi by Nozomi Kitay and GAL D, Japanese lyrics with the current word highlighted in yellow](https://cdn.chiambucket.com/tab5-spotify/lyrics-mix.gif)

The lyrics come from [LRCLIB](https://lrclib.net), a free and open lyrics library, because Spotify doesn't share its own lyrics with other apps. When a song isn't there, the screen tells you so.

## What you need

- An M5Stack Tab5, a USB-C cable and a computer with Chrome or Edge to install the firmware.
- A Spotify **Premium** account, which Spotify requires for apps like this one.
- A phone or computer on the same Wi-Fi network as the Tab5, for the one-time setup.

## Setting it up

Setup takes about five minutes, and everything after the first step happens from your phone or laptop.

### 1. Install the firmware

Plug the Tab5 into your computer with a USB-C cable, open [Flashdeck](https://flashdeck.shebang.pro) in Chrome or Edge and choose **Tab5 Spotify**. When you press **Install** and pick the Tab5 from the list the browser shows, the firmware installs straight from the browser in about a minute. The source code is on [GitHub](https://github.com/New-Kringster/Tab5Spotify) if you'd rather build it yourself.

### 2. Connect it to your Wi-Fi

The first time it starts, the Tab5 makes its own small Wi-Fi network and shows a QR code for joining it.

![The Tab5's Wi-Fi screen with three steps, a QR code, the network name and a password](https://cdn.chiambucket.com/tab5-spotify/screen-hotspot.png)

Scan the code with your phone's camera and the setup page opens, where you pick your home Wi-Fi, type its password and press **Save and connect**.

![The setup page on a phone, asking for the Wi-Fi network and password](https://cdn.chiambucket.com/tab5-spotify/setup-phone-wifi.png)

### 3. Open the setup page

Once it's on your Wi-Fi, the Tab5 shows another QR code. Open it on a phone or computer connected to the same Wi-Fi, and the page walks you through the rest. If you'd like to see what it looks like first, **Try the demo** plays two made-up songs without needing a Spotify account.

![The Tab5's Set up Spotify screen with a QR code and a Try the demo button](https://cdn.chiambucket.com/tab5-spotify/screen-login.png)

![The setup page, asking for a Spotify Client ID](https://cdn.chiambucket.com/tab5-spotify/setup-page.png)

### 4. Make your own Spotify app

To let the Tab5 talk to Spotify, you register it as an app in Spotify's developer dashboard, which sounds like more than it is, because it's only a short form.

1. Go to [developer.spotify.com/dashboard](https://developer.spotify.com/dashboard), log in with your Spotify account and press **Create app**.
2. Give it any name and description you like.
3. Under **Redirect URIs**, paste `http://127.0.0.1:8888/callback` exactly and press **Add**.
4. Tick **Web API**, agree to the terms and press **Save**.

![The Redirect URIs, API and terms part of Spotify's Create app form, filled in](https://cdn.chiambucket.com/tab5-spotify/setup-create-app.png)

Spotify then shows the app's page, and you copy the **Client ID** from the top of it.

### 5. Log in

Back on the setup page, paste the Client ID and press **Save Client ID**, and a **Log in** section appears underneath.

![The Log in section of the setup page, with the Log in with Spotify button](https://cdn.chiambucket.com/tab5-spotify/setup-login.png)

Press **Log in with Spotify**, then press **Agree** when Spotify asks for permission. The new tab ends on a page that doesn't load, which is expected, so copy that tab's whole address, paste it into the box on the setup page and press **Finish login**.

![The Log in section with the copied address pasted in, ready to finish logging in](https://cdn.chiambucket.com/tab5-spotify/setup-finish.png)

Now play something on Spotify, and the Tab5 picks it up within a few seconds. It remembers your Wi-Fi and your login, so after a restart it goes straight back to the music.

If you need the setup page again later, tap the gear in the top right corner of the player and the Tab5 shows its QR code once more. From there you can change the Wi-Fi, try the demo or log out.

![The Tab5's Settings screen with a QR code for the setup page and Back and Stop the demo buttons](https://cdn.chiambucket.com/tab5-spotify/screen-settings.png)

## If something goes wrong

If the Tab5 says **Spotify Premium needed**, the account that made the Spotify app doesn't have Premium. Upgrading that account fixes it, although Spotify can take a few hours to notice the change.

![The player saying Spotify Premium needed, with an empty cover](https://cdn.chiambucket.com/tab5-spotify/screen-premium.png)

If it says **Spotify no longer has this app**, the app has been deleted from the developer dashboard, so make a new one as in step 4 and paste its Client ID on the setup page.

## Sharing it with friends

Friends with their own Tab5 can install it the same way. They can make their own Spotify app by following the steps above, or you can add up to five of them to yours under **User Management** in the app's dashboard.

## A few limits

- Songs in scripts other than Latin, Korean and Japanese, such as Thai or Arabic, show empty boxes instead of letters.
- Installing a new version erases what the Tab5 remembers, so you'll need to set up the Wi-Fi and Spotify again afterwards.
