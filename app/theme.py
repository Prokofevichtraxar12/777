"""Цвета, типографика и локальные иллюстрации «Зарницы»."""

import sys
from functools import lru_cache
from pathlib import Path
from tkinter import font

import customtkinter as ctk
from PIL import Image

BG_APP = "#101216"
BG_HEADER = "#17191E"
BG_CARD = "#1D2026"
BG_CARD_HOVER = "#2C3039"
BG_INPUT = "#14171C"
BG_RAISED = "#272B33"
BORDER = "#363B45"
EDGE = "#454B57"
ACCENT = "#FF8B38"
ACCENT_HOVER = "#FFA956"
ACCENT_DIM = "#3B2B22"
ACCENT_EDGE = "#8D512D"
ON_ACCENT = "#241407"
TEXT = "#F5F6F8"
TEXT_MUTED = "#ABB3C1"
SUBTLE = "#939DAD"
SUCCESS = "#63D9AB"
DANGER = "#FF8987"
WARNING = "#FFB66B"

CORNER = 17
PAD = 20
BRAND = Path(__file__).with_name("brand")


def _fonts(family, mono):
    global FONT_FAMILY, FONT_TITLE, FONT_H1, FONT_H2, FONT_BODY, FONT_SMALL, FONT_MONO, FONT_CAPTION
    FONT_FAMILY = family
    FONT_TITLE = (family, 29, "bold")
    FONT_H1 = (family, 19, "bold")
    FONT_H2 = (family, 14, "bold")
    FONT_BODY = (family, 14)
    FONT_SMALL = (family, 13)
    FONT_CAPTION = (family, 12, "bold")
    FONT_MONO = (mono, 13)


_fonts("Segoe UI" if sys.platform == "win32" else "Inter", "DejaVu Sans Mono")


def setup(root):
    """Choose fonts present on this PC, including Tk's native parts of controls."""
    available = set(font.families(root))
    body = next((f for f in ("Inter", "Segoe UI", "SF Pro Text", "Noto Sans", "DejaVu Sans")
                 if f in available), font.nametofont("TkDefaultFont", root=root).actual("family"))
    mono = next((f for f in ("JetBrains Mono", "Consolas", "Menlo", "DejaVu Sans Mono")
                 if f in available), font.nametofont("TkFixedFont", root=root).actual("family"))
    _fonts(body, mono)
    ctk.set_appearance_mode("dark")
    defaults = ctk.ThemeManager.theme
    defaults["CTkFont"].update(family=body, size=14)
    defaults["CTkLabel"].update(text_color=TEXT)
    defaults["CTkScrollbar"].update(button_color=EDGE, button_hover_color=SUBTLE)
    defaults["CTkSwitch"].update(fg_color=EDGE, progress_color=ACCENT,
                                 button_color=TEXT, button_hover_color="#FFFFFF", text_color=TEXT)
    defaults["CTkCheckBox"].update(fg_color=ACCENT, hover_color=ACCENT_HOVER,
                                   checkmark_color=ON_ACCENT, border_width=2,
                                   border_color="#6B7381", text_color=TEXT)
    defaults["DropdownMenu"].update(fg_color=BG_RAISED, hover_color="#434A56", text_color=TEXT)


@lru_cache(maxsize=48)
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


def icon(name, size=20):
    return image(name + "-icon", size)
