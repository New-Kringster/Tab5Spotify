#!/usr/bin/env python3
"""Every lyric style for one song, rendered by the host build and stacked in a synced grid.

    tools/lyricsgrid.py song.json cover.jpg "Title" "Artist" dur_ms out_dir [--jobs N]

song.json: a lyr message (the "expected" of a tests/lrclib case), or fixture:1 / fixture:2.
cover.jpg: any size; it is scaled to the Tab5's 480x480 RGB565 for the cover colour.
Writes out_dir/<Style>.mp4 (1280x720, one per style) and out_dir/grid.mp4 (1920x1080: seven
styles at 640x360 and a title card with the cover, a clock and a progress bar). Every video
starts at the song's 0:00 and runs its full length at 30 fps, with no sound: lay the track
under it from 0:00 and the words land on time.
"""
import argparse
import concurrent.futures as cf
import os
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw, ImageFilter, ImageFont

FW = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROGRAM = os.path.join(FW, ".pio/build/lyricsvid/program")
FONTS = os.path.join(FW, "assets/fonts")
LATIN, LATIN_BOLD, CJK = (os.path.join(FONTS, f) for f in ("archivo-600.ttf", "archivo-i900.ttf", "cjk_700.ttf"))
STYLES = ["Classic", "Bloom", "Paper", "Brutal", "Soft", "Marker", "Mix"]
FPS, CW, CH = 30, 640, 360


def cjk(ch):
    o = ord(ch)
    return 0x1100 <= o <= 0x11FF or 0x3000 <= o <= 0x9FFF or 0xAC00 <= o <= 0xD7AF or 0xFF00 <= o <= 0xFFEF


def runs(text):
    """Split text into (is_cjk, chunk) runs so each chunk is drawn with a font that has it."""
    out = []
    for ch in text:
        c = cjk(ch)                                          # spaces too: the CJK subset has none
        if out and out[-1][0] == c: out[-1][1] += ch
        else: out.append([c, ch])
    return out


def width(text, latin, size):
    return sum(ImageFont.truetype(CJK if c else latin, size).getlength(t) for c, t in runs(text))


def draw_text(d, xy, text, latin, size, fill):
    x, y = xy
    for c, t in runs(text):
        f = ImageFont.truetype(CJK if c else latin, size)
        d.text((x, y), t, font=f, fill=fill)
        x += f.getlength(t)


def fit_title(title, maxw):
    """One row as big as fits down to 56 px, else two rows split where the wider one is narrowest
    (no word left alone), as big as fits: the artist must still end above the clock."""
    for size in range(76, 54, -2):
        if width(title, LATIN_BOLD, size) <= maxw: return size, [title]
    words = title.split(" ")
    for size in range(66, 30, -2):
        splits = [(" ".join(words[:i]), " ".join(words[i:])) for i in range(1, len(words))]
        best = min(splits, key=lambda r: max(width(t, LATIN_BOLD, size) for t in r), default=None)
        if best and max(width(t, LATIN_BOLD, size) for t in best) <= maxw: return size, list(best)
    return 30, [title]


def title_card(cover, title, artist, path):
    """1280x360: the blurred cover behind, the cover, the title and artist; the bar is drawn by ffmpeg."""
    W, H = 2 * CW, CH
    src = Image.open(cover).convert("RGB")
    bg = src.resize((W, W)).crop((0, (W - H) // 2, W, (W + H) // 2)).filter(ImageFilter.GaussianBlur(48))
    bg = Image.blend(bg, Image.new("RGB", (W, H), (8, 8, 10)), 0.62)
    art = src.resize((280, 280), Image.LANCZOS)
    mask = Image.new("L", art.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, 279, 279), 14, fill=255)
    bg.paste(art, (40, 40), mask)
    d = ImageDraw.Draw(bg)
    x, maxw = 360, W - 360 - 48
    draw_text(d, (x, 40), "7 LYRIC STYLES, IN SYNC", LATIN, 20, (170, 170, 178))
    size, rows = fit_title(title, maxw)
    y = 72
    for r in rows:
        draw_text(d, (x, y), r, LATIN_BOLD, size, (255, 255, 255)); y += int(size * 1.08)
    draw_text(d, (x, y + 6), artist, LATIN, 36, (225, 225, 230))
    return bg.save(path)


def render(song, rgb565, style, secs, out):
    """One style, full length, piped from the renderer straight into x264."""
    env = dict(os.environ, LY_CAP_KB="9216")         # the Tab5's mask cache
    r = subprocess.Popen([PROGRAM, song, rgb565, "pipe", style, "0", f"{secs:.3f}"], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, env=env)
    enc = subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb565le", "-s", "1280x720",
                          "-r", str(FPS), "-i", "-", "-c:v", "libx264", "-preset", "medium", "-crf", "16",
                          "-pix_fmt", "yuv420p", "-threads", "4", "-movflags", "+faststart", out],
                         stdin=r.stdout, capture_output=True)
    r.stdout.close()
    log = r.stderr.read().decode().strip()
    if r.wait() or enc.returncode: raise RuntimeError(f"{style}: {log} {enc.stderr.decode()}")
    return "\n".join(log.splitlines()[-2:])           # failed draws (must be 0), then the timing summary


def grid(videos, card, secs, out):
    total = int(secs)
    tc = "%{eif\\:floor(t/60)\\:d}\\:%{eif\\:mod(floor(t)\\,60)\\:d\\:2}"
    bar_w, bar_x, bar_y = 2 * CW - 360 - 48, 360, CH - 44
    f = []
    for i, s in enumerate(STYLES):
        f.append(f"[{i}:v]scale={CW}:{CH}:flags=lanczos,setsar=1,"
                 f"drawtext=fontfile='{LATIN}':text='{s}':fontsize=22:fontcolor=white:x=14:y=12:"
                 f"box=1:boxcolor=black@0.55:boxborderw=8[c{i}]")
    n = len(STYLES)
    f.append(f"color=c=0x3a3a40:s={bar_w}x6:r={FPS}:d={secs:.3f}[track]")
    f.append(f"color=c=white:s={bar_w}x6:r={FPS}:d={secs:.3f}[fill]")
    f.append(f"[track][fill]overlay=x='-w+w*t/{secs:.3f}':y=0:eval=frame[bar]")
    f.append(f"[{n}:v]setsar=1[cardin]")
    f.append(f"[cardin][bar]overlay=x={bar_x}:y={bar_y}:shortest=1,"
             f"drawtext=fontfile='{LATIN}':text='{tc}':fontsize=24:fontcolor=white:x={bar_x}:y={bar_y - 36},"
             f"drawtext=fontfile='{LATIN}':text='{total // 60}\\:{total % 60:02d}':fontsize=24:fontcolor=0xb0b0b8:"
             f"x={bar_x + bar_w}-tw:y={bar_y - 36}[card]")
    cells = "".join(f"[c{i}]" for i in range(n)) + "[card]"
    layout = "|".join([f"{(i % 3) * CW}_{(i // 3) * CH}" for i in range(n)] + [f"{CW}_{2 * CH}"])
    f.append(f"{cells}xstack=inputs={n + 1}:layout={layout}:fill=black,"
             f"drawbox=x={CW - 1}:y=0:w=2:h={2 * CH}:color=black:t=fill,drawbox=x={2 * CW - 1}:y=0:w=2:h={2 * CH}:color=black:t=fill,"
             f"drawbox=x=0:y={CH - 1}:w={3 * CW}:h=2:color=black:t=fill,drawbox=x=0:y={2 * CH - 1}:w={3 * CW}:h=2:color=black:t=fill,"
             f"drawbox=x={CW - 1}:y={2 * CH}:w=2:h={CH}:color=black:t=fill[v]")
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as g: g.write(";\n".join(f))
    inputs = sum((["-i", v] for v in videos), []) + ["-loop", "1", "-framerate", str(FPS), "-t", f"{secs:.3f}", "-i", card]
    subprocess.run(["ffmpeg", "-v", "error", "-y", *inputs, "-filter_complex_script", g.name, "-map", "[v]",
                    "-t", f"{secs:.3f}", "-r", str(FPS), "-c:v", "libx264", "-preset", "medium", "-crf", "18",
                    "-pix_fmt", "yuv420p", "-movflags", "+faststart", out], check=True)
    os.unlink(g.name)


def main():
    a = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    a.add_argument("song"); a.add_argument("cover"); a.add_argument("title"); a.add_argument("artist")
    a.add_argument("dur_ms", type=int); a.add_argument("out")
    a.add_argument("--jobs", type=int, default=4, help="styles rendered at once")
    a.add_argument("--no-build", action="store_true")
    a.add_argument("--grid-only", action="store_true", help="reuse out_dir's style videos; redo the card and grid")
    o = a.parse_args()
    if not (o.no_build or o.grid_only): subprocess.run(["pio", "run", "-e", "lyricsvid", "-s"], cwd=FW, check=True)
    os.makedirs(o.out, exist_ok=True)
    secs = o.dur_ms / 1000
    videos = [os.path.join(o.out, f"{s}.mp4") for s in STYLES]
    if not o.grid_only:
        rgb565 = os.path.join(o.out, "cover.rgb565")
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", o.cover, "-vf", "scale=480:480", "-f", "rawvideo",
                        "-pix_fmt", "rgb565le", rgb565], check=True)
        with cf.ThreadPoolExecutor(o.jobs) as ex:
            for line in ex.map(lambda sv: render(o.song, rgb565, sv[0], secs, sv[1]), zip(STYLES, videos)): print(line)
        os.unlink(rgb565)
    card = os.path.join(o.out, "card.png")
    title_card(o.cover, o.title, o.artist, card)
    grid(videos, card, secs, os.path.join(o.out, "grid.mp4"))
    print(os.path.join(o.out, "grid.mp4"))


if __name__ == "__main__":
    sys.exit(main())
