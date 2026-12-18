#!/usr/bin/env python3
"""Генерация иконки MILStudio: assets/icon.ico (для .exe) и assets/icon.png
(для окна). Тёмный скруглённый квадрат, янтарная молния-связь."""

import os

from PIL import Image, ImageDraw

SIZES_ICO = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
BG = (15, 17, 21, 255)
ACCENT = (232, 163, 61, 255)
BOLT = [
    (0.56, 0.08), (0.24, 0.58), (0.44, 0.58),
    (0.38, 0.92), (0.76, 0.38), (0.54, 0.38),
]


def draw(size):
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    radius = int(size * 0.22)
    d.rounded_rectangle([0, 0, size - 1, size - 1], radius=radius, fill=BG)
    pts = [(int(x * size), int(y * size)) for x, y in BOLT]
    d.polygon(pts, fill=ACCENT)
    return img


def main():
    out_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "assets")
    os.makedirs(out_dir, exist_ok=True)

    base = draw(256)
    base.save(os.path.join(out_dir, "icon.png"))

    ico = draw(256)
    ico.save(os.path.join(out_dir, "icon.ico"), sizes=SIZES_ICO)
    print("Иконки записаны в " + out_dir)


if __name__ == "__main__":
    main()
