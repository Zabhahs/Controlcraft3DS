# Promo reel (Instagram Reels, 1080×1920)

The 3DS screens in the reel are real output from `3ds/source/ui.c`, rendered on a PC by `3ds/tools/render_test.c`.
The device, the PC panel and the captions are drawn by `reel.html`.

Rebuild (needs Node with Playwright, ffmpeg, Python with numpy):

```sh
# 1. screens: dump the app's built-in font, run the render test, convert BMP -> PNG into assets/
gcc -O1 -I3ds/source -o dumpfont media/reel/dumpfont.c 3ds/source/ui.c 3ds/source/cache.c 3ds/source/led.c -lm && ./dumpfont font.bin
gcc -O1 -o render_test 3ds/tools/render_test.c 3ds/source/ui.c 3ds/source/cache.c 3ds/source/led.c -lm
mkdir -p out && ./render_test font.bin out
for f in out/*.bmp; do ffmpeg -y -i "$f" "media/reel/assets/$(basename "${f%.bmp}").png"; done

# 2. video + audio
cd media/reel
node render.js preview 2.5,12.4      # stills, to check a moment
node render.js video silent.mp4 30 33
python3 audio.py                     # music.wav: chiptune + taps synced to the timeline
ffmpeg -i silent.mp4 -i music.wav -c:v copy -c:a aac -b:a 192k -ac 2 -shortest -movflags +faststart ../controlcraft3ds_reel.mp4
```

The timeline (captions, screen changes, stylus taps, button → action pairs) is in `render(t)` in `reel.html`.
