#!/usr/bin/env python3
"""Build a Xiaomi splash image: black panel, the Apple mark, "powered by iOS".

  tools/mk-splash.py out/splash-ios.img [WIDTHxHEIGHT]

The container is what ABL's LinuxLoader reads from the `splash` partition:

    "SPLASH!!!" | u32 version=1 | u32 images=1 | u32 offset[1]
    then, at that offset, a 24-bit BMP (bottom-up, as PIL writes it).

The Apple silhouette is the one the shim's boot menu rasterizes
(`shim/menu_logos.h`): Font Awesome Free 6.7.2 "apple" (CC BY 4.0). The mark
belongs to Apple Inc.; this is a hobby port's boot logo, not a product.
"""
import importlib.util
import os
import struct
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf'


def apple_mask(px_per_unit=1.6):
    spec = importlib.util.spec_from_file_location(
        'gml', os.path.join(ROOT, 'tools', 'gen-menu-logos.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    g = m.rasterize(m.APPLE_D, px_per_unit)
    full = float(g.sup)
    return [[g.px[y][x] / full for x in range(g.w)] for y in range(g.h)], g.w, g.h


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'out/splash-ios.img'
    size = sys.argv[2] if len(sys.argv) > 2 else '1440x3200'
    w, h = (int(v) for v in size.lower().split('x'))

    img = Image.new('RGB', (w, h), (0, 0, 0))
    d = ImageDraw.Draw(img)

    mask, mw, mh = apple_mask(1.6)
    scale = min(w * 0.42 / mw, h * 0.26 / mh)
    tw, th = int(mw * scale), int(mh * scale)
    logo = Image.new('RGB', (tw, th), (0, 0, 0))
    px = logo.load()
    for y in range(th):
        my = min(mh - 1, int(y / scale))
        for x in range(tw):
            mx = min(mw - 1, int(x / scale))
            v = mask[my][mx]
            if v > 0.02:
                c = int(255 * min(1.0, v))
                px[x, y] = (c, c, c)
    img.paste(logo, ((w - tw) // 2, int(h * 0.32)))

    text = 'powered by iOS'
    fsize = max(28, int(w * 0.055))
    font = ImageFont.truetype(FONT, fsize)
    tw2 = d.textlength(text, font=font)
    d.text(((w - tw2) / 2, int(h * 0.62)), text, fill=(235, 235, 235), font=font)

    bmp = out + '.bmp'
    img.save(bmp, 'BMP')
    blob = open(bmp, 'rb').read()

    hdr = b'SPLASH!!!' + struct.pack('<II', 1, 1) + struct.pack('<I', 16)
    open(out, 'wb').write(hdr + blob)
    print(f'{out}: {len(hdr) + len(blob)} bytes, {w}x{h}, logo {tw}x{th}')


if __name__ == '__main__':
    main()
