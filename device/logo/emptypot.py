#!/usr/bin/env python3
"""The boot logo's two forms, from boot.jpg (640x480, the pot with its red
contents, right side up).
usage: emptypot.py <boot.jpg> <empty.jpg> <logo.argb>

empty.jpg: the pot emptied, for U-Boot's LOGO partition: its red contents
become background, so U-Boot's gray rendering of the video layer loses
nothing; the fringe where the fill met the white outline turns gray.
logo.argb: the full pot as /dev/fb0 holds a frame (ARGB8888, little
endian), for chutney_drm to show at load."""
import sys

from PIL import Image

src, out_jpg, out_argb = sys.argv[1:]
im = Image.open(src).convert('RGB')
assert im.size == (640, 480), im.size
bg = im.getpixel((2, 2))
empty = im.copy()
px, ep = im.load(), empty.load()
for y in range(im.height):
    for x in range(im.width):
        r, g, b = px[x, y]
        if r - max(g, b) > 25:
            ep[x, y] = bg if g < 100 else ((g + b) // 2,) * 3
empty.save(out_jpg, quality=92, subsampling=0)
with open(out_argb, 'wb') as f:
    f.write(im.convert('RGBA').tobytes('raw', 'BGRA'))
