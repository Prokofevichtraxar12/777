#!/usr/bin/env python3
"""Иконки «Зарницы» для окна приложения и Windows."""

import os

from PIL import Image

SIZES_ICO = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
MARK = os.path.join(os.path.dirname(os.path.abspath(__file__)), "brand", "zarnitsa.png")


def draw(size):
    with Image.open(MARK) as img:
        return img.resize((size, size), Image.Resampling.LANCZOS)


def main():
    out_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "assets")
    os.makedirs(out_dir, exist_ok=True)

    base = draw(256)
    base.save(os.path.join(out_dir, "icon.png"))

    base.save(os.path.join(out_dir, "icon.ico"), sizes=SIZES_ICO)
    print("Иконки записаны в " + out_dir)


if __name__ == "__main__":
    main()
