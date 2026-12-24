#!/usr/bin/env python3
"""Regenerates resources/installer/*.bmp from resources/icons/icon.png (needs Pillow).

Run from the repository root:  python packaging/windows/make-installer-art.py
The BMPs are committed, so a normal build never needs this script.
"""
from PIL import Image, ImageDraw, ImageFont

BG, PANEL, TEXT, MUTED, ACCENT = "#02211e", "#07302b", "#f4eedd", "#b9cfc8", "#e8d9b5"
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
FONT_REG = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"


def font(path, size):
    try:
        return ImageFont.truetype(path, size)
    except OSError:
        return ImageFont.load_default()


icon = Image.open("resources/icons/icon.png").convert("RGBA")


def paste_icon(img, size, xy):
    img.paste(icon.resize((size, size), Image.LANCZOS), xy, icon.resize((size, size), Image.LANCZOS))


def centered(draw, w, y, text, f, fill):
    tw = draw.textlength(text, font=f)
    draw.text(((w - tw) / 2, y), text, font=f, fill=fill)


# NSIS welcome/finish side image: 164 x 314.
w, h = 164, 314
img = Image.new("RGB", (w, h), BG)
d = ImageDraw.Draw(img)
d.rectangle([0, 0, w, 6], fill=ACCENT)
paste_icon(img, 96, ((w - 96) // 2, 70))
centered(d, w, 186, "Btrfs", font(FONT, 18), TEXT)
centered(d, w, 210, "Retriever", font(FONT, 18), TEXT)
centered(d, w, 250, "Midg.Inc Forensics", font(FONT_REG, 10), MUTED)
img.save("resources/installer/welcome.bmp")

# WiX banner: 493 x 58.
w, h = 493, 58
img = Image.new("RGB", (w, h), BG)
d = ImageDraw.Draw(img)
d.rectangle([0, h - 3, w, h], fill=ACCENT)
paste_icon(img, 40, (w - 54, 7))
d.text((16, 18), "Btrfs Retriever", font=font(FONT, 18), fill=TEXT)
img.save("resources/installer/banner.bmp")

# WiX welcome/finish background: 493 x 312 (the dialog text sits on its right side).
w, h = 493, 312
img = Image.new("RGB", (w, h), "#ffffff")
d = ImageDraw.Draw(img)
d.rectangle([0, 0, 164, h], fill=BG)
d.rectangle([0, 0, 164, 6], fill=ACCENT)
paste_icon(img, 96, (34, 70))
centered_w = 165
tw = d.textlength("Btrfs", font=font(FONT, 18))
d.text(((centered_w - tw) / 2, 186), "Btrfs", font=font(FONT, 18), fill=TEXT)
tw = d.textlength("Retriever", font=font(FONT, 18))
d.text(((centered_w - tw) / 2, 210), "Retriever", font=font(FONT, 18), fill=TEXT)
img.save("resources/installer/dialog.bmp")
