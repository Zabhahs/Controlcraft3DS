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

# 2. real footage (not committed): put the phone clip and photo in media/reel/real/
#    HLG (iPhone HDR) -> SDR, portrait 1080x1920, 30 fps frame sequences
TM="zscale=t=linear:npl=203,format=gbrpf32le,zscale=p=bt709,tonemap=hable:desat=0,zscale=t=bt709:m=bt709:r=tv,format=yuv420p,scale=1080:1920,fps=30"
mkdir -p media/reel/real/a media/reel/real/b
ffmpeg -ss 0.4  -t 4.5 -i clip.mov -vf "$TM" -q:v 3 media/reel/real/a/%04d.jpg   # hook: gameplay + map + inventory
ffmpeg -ss 11.3 -t 3.4 -i clip.mov -vf "$TM" -q:v 3 media/reel/real/b/%04d.jpg   # mirrored mod menu, cursor in sync
cp photo.jpg media/reel/real/photo.jpg                                          # upright (EXIF already applied)

# 3. video + audio (42.5 s; the segment list is TL in reel.html)
cd media/reel
node render.js preview 2.5,12.4      # stills, to check a moment
node render.js video silent.mp4 30 42.5
python3 audio.py                     # music.wav: chiptune + taps synced to the timeline
ffmpeg -i silent.mp4 -i music.wav -c:v copy -c:a aac -b:a 192k -ac 2 -shortest -movflags +faststart ../controlcraft3ds_reel.mp4
```

The timeline (captions, screen changes, stylus taps, button → action pairs) is in `render(t)` in `reel.html`.
