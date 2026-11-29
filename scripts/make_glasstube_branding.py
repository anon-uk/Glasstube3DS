#!/usr/bin/env python3
"""Generates the Glasstube HOME Menu icon (48x48) and banner (256x128) in resource/glasstube/.

Material 3 Expressive look: primary #6750A4 / primary-container #EADDFF, a squircle tile with a rounded play mark and
a soft "glass" highlight. Run from the repository root: python3 scripts/make_glasstube_branding.py
"""
from PIL import Image, ImageDraw, ImageFont, ImageFilter

PRIMARY = (0x67, 0x50, 0xA4)
ON_PRIMARY = (0xFF, 0xFF, 0xFF)
CONTAINER = (0xEA, 0xDD, 0xFF)
SURFACE_DARK = (0x14, 0x12, 0x18)
TERTIARY = (0x7D, 0x52, 0x60)
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"


def tile(size, scale=4):
    s = size * scale
    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    r = int(s * 0.30)  # expressive, rounder than a plain rounded square
    # vertical tonal gradient primary -> tertiary inside the squircle
    grad = Image.new("RGBA", (s, s))
    gd = ImageDraw.Draw(grad)
    for y in range(s):
        t = y / (s - 1)
        c = tuple(int(PRIMARY[i] * (1 - t) + TERTIARY[i] * t) for i in range(3)) + (255,)
        gd.line([(0, y), (s, y)], fill=c)
    mask = Image.new("L", (s, s), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, s - 1, s - 1], radius=r, fill=255)
    img.paste(grad, (0, 0), mask)
    # glass highlight: translucent ellipse on the upper half
    hl = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    ImageDraw.Draw(hl).ellipse([-s * 0.25, -s * 0.55, s * 1.25, s * 0.42], fill=(255, 255, 255, 46))
    hl_mask = Image.new("L", (s, s), 0)
    hl_mask.paste(mask)
    img = Image.alpha_composite(img, Image.composite(hl, Image.new("RGBA", (s, s), (0, 0, 0, 0)), hl_mask))
    # rounded play mark in primary-container
    d = ImageDraw.Draw(img)
    cx, cy, w = s * 0.53, s * 0.5, s * 0.36
    pts = [(cx - w * 0.45, cy - w * 0.55), (cx - w * 0.45, cy + w * 0.55), (cx + w * 0.55, cy)]
    play = Image.new("L", (s, s), 0)
    ImageDraw.Draw(play).polygon(pts, fill=255)
    play = play.filter(ImageFilter.MaxFilter(int(scale * 2) * 2 + 1)).filter(ImageFilter.GaussianBlur(scale))
    play = play.point(lambda v: 255 if v > 128 else 0)
    img.paste(Image.new("RGBA", (s, s), CONTAINER + (255,)), (0, 0), play)
    return img.resize((size, size), Image.LANCZOS)


def main():
    tile(48).save("resource/glasstube/icon.png")
    banner = Image.new("RGBA", (256, 128), (0, 0, 0, 0))
    card = Image.new("RGBA", (256, 128), (0, 0, 0, 0))
    ImageDraw.Draw(card).rounded_rectangle([8, 18, 247, 109], radius=34, fill=SURFACE_DARK + (255,))
    banner = Image.alpha_composite(banner, card)
    banner.alpha_composite(tile(64), (22, 32))
    d = ImageDraw.Draw(banner)
    d.text((98, 44), "Glasstube", font=ImageFont.truetype(FONT, 25), fill=CONTAINER + (255,))
    d.text((100, 76), "YouTube for 3DS", font=ImageFont.truetype(FONT, 12), fill=(0xCA, 0xC4, 0xD0, 255))
    banner.save("resource/glasstube/banner.png")


if __name__ == "__main__":
    main()
