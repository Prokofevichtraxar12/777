"""Светлая тема «Атлас»."""

import sys
from functools import lru_cache
from pathlib import Path

import customtkinter as ctk
from PIL import Image

BG_APP = "#F3F6FA"
BG_CARD = "#FFFFFF"
BG_CARD_HOVER = "#EDF3FF"
BG_INPUT = "#F7F9FD"
BORDER = "#D8E0EC"
ACCENT = "#255CDE"
ACCENT_HOVER = "#194BBC"
ACCENT_DIM = "#E1EBFF"
TEXT = "#17233B"
TEXT_MUTED = "#596B85"
SUCCESS = "#13805A"
DANGER = "#BA3344"
WARNING = "#90500B"

FONT_FAMILY = "Segoe UI" if sys.platform == "win32" else "Inter"
FONT_TITLE = (FONT_FAMILY, 27, "bold")
FONT_H1 = (FONT_FAMILY, 19, "bold")
FONT_H2 = (FONT_FAMILY, 14, "bold")
FONT_BODY = (FONT_FAMILY, 14)
FONT_SMALL = (FONT_FAMILY, 13)
FONT_MONO = ("Consolas" if sys.platform == "win32" else "DejaVu Sans Mono", 13)

CORNER = 15
PAD = 20
BRAND = Path(__file__).with_name("brand")


@lru_cache(maxsize=24)
def _source(name):
    path = BRAND / (name + ".png")
    if not path.is_file():
        return None
    with Image.open(path) as source:
        return source.convert("RGBA")


def image(name, size):
    """Кэшируем только исходники: PhotoImage привязан к конкретному окну Tk."""
    source = _source(name)
    if source is None:
        return None
    scale = size / max(source.size)
    return ctk.CTkImage(light_image=source,
                        size=tuple(round(n * scale) for n in source.size))


def icon(name, size=18):
    return image(name + "-icon", size)
