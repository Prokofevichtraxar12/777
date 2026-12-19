"""Shared desktop controls. Native Tk text stays sharp above the shaded surfaces."""

import time
import tkinter as tk
from functools import lru_cache

import customtkinter as ctk
from PIL import Image, ImageDraw, ImageEnhance, ImageTk

import theme
from motion import mix, pulse


def row(parent, **kw):
    return ctk.CTkFrame(parent, fg_color="transparent", **kw)


class Card(ctk.CTkFrame):
    def __init__(self, parent, **kw):
        super().__init__(parent, fg_color=theme.BG_CARD, corner_radius=theme.CORNER,
                         border_width=1, border_color=theme.BORDER, **kw)

    def _draw(self, no_color_updates=False):
        # Resizing a sibling can deliver a final Configure during Tk teardown.
        if not self._canvas.winfo_exists():
            return
        super()._draw(no_color_updates)
        # The top edge catches light, the bottom edge falls into shadow.
        w = self._apply_widget_scaling(self._current_width)
        h = self._apply_widget_scaling(self._current_height)
        r = self._apply_widget_scaling(self._corner_radius)
        self._canvas.delete("rim")
        if w > 2 * r and h > 2 * r:
            for y, color in ((0, theme.EDGE), (h - 2, "#171A20"), (h - 1, "#080A0D")):
                self._canvas.create_line(r, y, w - r, y, fill=color, tags="rim")


def card(parent):
    return Card(parent)


class LogBox(ctk.CTkTextbox):
    """CTk 5.2 schedules a recurring scrollbar check, even in a closed popup."""

    _poll = None

    def after(self, ms, func=None, *args):
        self._poll = super().after(ms, func, *args)
        return self._poll

    def destroy(self):
        if self._poll is not None:
            self.after_cancel(self._poll)
        super().destroy()


def h1(parent, text, icon=None):
    return ctk.CTkLabel(parent, text=("  " if icon else "") + text, font=theme.FONT_H1,
                        image=theme.icon(icon, 26) if icon else None, compound="left",
                        text_color=theme.TEXT, anchor="w", justify="left")


def h2(parent, text):
    return ctk.CTkLabel(parent, text=text, font=theme.FONT_H2, text_color=theme.TEXT)


def muted(parent, text, **kw):
    kw.setdefault("height", 22)
    return ctk.CTkLabel(parent, text=text, font=theme.FONT_SMALL,
                        text_color=theme.TEXT_MUTED, **kw)


def title(parent, text):
    return ctk.CTkLabel(parent, text=text, font=theme.FONT_TITLE, text_color=theme.TEXT)


def rule(parent, padx=0, pady=0):
    tk.Frame(parent, height=1, bg=theme.BORDER).pack(fill="x", padx=padx, pady=pady)


def wrap(label, limit=940):
    """Follow available width (including when a window is resized or scaled)."""
    def resize(event):
        width = max(60, min(limit, round(label._reverse_widget_scaling(event.width)) - 6))
        if label.cget("wraplength") != width:
            label.configure(wraplength=width)

    label.configure(anchor="w", justify="left")
    tk.Misc.bind(label, "<Configure>", resize, "+")
    return label


@lru_cache(maxsize=128)
def _plate(width, height, radius, face, border, primary):
    """Soft bevel with a flat middle for the native button label and icon."""
    depth = min(10, height // 5)
    rim = Image.new("RGB", (1, height), face)
    draw = ImageDraw.Draw(rim)
    for i in range(depth):
        weight = (1 - i / depth) ** 2
        draw.point((0, i), mix(face, "#FFFFFF", weight * (.46 if primary else .14)))
        draw.point((0, height - 1 - i), mix(face, "#000000", weight * .37))
    draw.point((0, 0), mix(border, "#FFFFFF", .32 if primary else .12))
    draw.point((0, height - 1), mix(border, "#000000", .35))
    plate = rim.resize((width, height))
    mask = Image.new("L", (width * 2, height * 2))
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, width * 2 - 1, height * 2 - 1),
                                          radius=radius * 2, fill=255)
    plate.putalpha(mask.resize((width, height), Image.Resampling.LANCZOS))
    return plate


class Button(ctk.CTkButton):
    """Animate only the surface; the command and disabled state are still CTk's."""

    def __init__(self, parent, text, command, *, kind="secondary", breathe=False, **kw):
        self.kind = kind
        self._breathe = breathe
        self._selected = self._over = self._focused = False
        self._level = self._pressed_at = 0
        self._last_frame = time.perf_counter()
        self._clock = getattr(parent._root(), "motion", None)
        self._skin = None
        primary = kind == "primary"
        kw.setdefault("height", 42 if primary else 38)
        kw.setdefault("width", 1)
        kw.setdefault("corner_radius", 10)
        kw.setdefault("border_spacing", 7 if text else 3)
        kw.setdefault("font", theme.FONT_H2 if primary else theme.FONT_BODY)
        kw.setdefault("text_color", theme.ON_ACCENT if primary else theme.TEXT)
        super().__init__(parent, text=text, command=command, hover=False,
                         fg_color=theme.ACCENT if primary else theme.BG_RAISED,
                         border_color=theme.EDGE, border_width=1,
                         text_color_disabled=theme.SUBTLE, **kw)
        self._canvas.configure(takefocus=True)
        self._canvas.bind("<FocusIn>", lambda _: self._focus(True))
        self._canvas.bind("<FocusOut>", lambda _: self._focus(False))
        for key in ("<Return>", "<space>"):
            self._canvas.bind(key, self._clicked)
        if self._clock:
            self._clock.watch(self, self._frame)

    def select(self, selected):
        self._selected = selected
        self.configure(text_color=theme.ACCENT_HOVER if selected else theme.TEXT_MUTED)
        if self._image:
            self._update_image()
            self.breathe(selected)

    def breathe(self, active):
        self._breathe = active
        self._start()

    def _draw(self, no_color_updates=False):
        super()._draw(no_color_updates)
        self._skin = None
        self._paint(0, 0)

    def _start(self):
        if self._clock:
            self._clock.run(self, self._frame)
        else:
            self._frame(time.perf_counter(), False)

    def _on_enter(self, event=None):
        self._over = True
        self._start()

    def _on_leave(self, event=None):
        self._over = False
        self._start()

    def _focus(self, active):
        self._focused = active
        self._start()

    def _clicked(self, event=None):
        if self._state != "disabled":
            self._pressed_at = time.perf_counter()
            self._start()
            self.invoke()

    def _frame(self, now, animate):
        enabled = self._state != "disabled"
        target = int(enabled and (self._over or self._focused))
        dt = min(.035, now - self._last_frame)
        self._last_frame = now
        self._level += (target - self._level) * (min(1, dt * 13) if animate else 1)
        pressed = max(0, 1 - (now - self._pressed_at) / .28) if animate and enabled else 0
        breathing = self._breathe and enabled
        glow = pulse(now, 3.8) if breathing and animate else 0
        self._paint(round(self._level * 20) / 20 - pressed, round(glow * 16) / 16)
        return breathing or pressed > 0 or abs(target - self._level) > .002

    def _paint(self, hover, glow):
        disabled = self._state == "disabled"
        primary = self.kind == "primary" and not disabled
        if disabled:
            face, edge = theme.BG_RAISED, theme.BORDER
        elif primary:
            face = mix(theme.ACCENT, theme.ACCENT_HOVER, .44 * glow + .56 * max(hover, 0))
            edge = mix("#EA6922", "#FFF1AB", .67 * glow)
        elif self.kind == "nav":
            base = theme.ACCENT_DIM if self._selected else self._apply_appearance_mode(self._bg_color)
            face = mix(base, theme.BG_CARD_HOVER if not self._selected else "#503629", max(0, hover))
            edge = mix(theme.ACCENT_EDGE, theme.ACCENT, glow * .42) if self._selected else face
        else:
            face = mix(self._fg_color, "#39404C", max(0, hover))
            edge = mix(theme.EDGE, theme.ACCENT, max(.6 * glow, .55 * max(0, hover)))
        if hover < 0:
            face = mix(face, "#000000", min(.16, -hover * .16))
        if self._focused and not disabled:
            edge = theme.ACCENT_HOVER
        width, height, radius = (round(self._apply_widget_scaling(v)) for v in
                                 (self._current_width, self._current_height, self._corner_radius))
        skin = width, height, face, edge
        if self._skin == skin or min(width, height) < 3:
            return
        self._skin = skin
        self._canvas.configure(cursor="arrow" if disabled else "hand2")
        self._canvas.itemconfig("inner_parts", fill=face, outline=face)
        self._canvas.itemconfig("border_parts", fill=edge, outline=edge)
        for label in (self._image_label, self._text_label):
            if label is not None:
                label.configure(bg=face, cursor="arrow" if disabled else "hand2")
        if self._selected and self._image_label is not None:
            size = tuple(round(self._apply_widget_scaling(n)) for n in self._image.cget("size"))
            icon = self._image.cget("light_image").resize(size, Image.Resampling.LANCZOS)
            self._shine = ImageTk.PhotoImage(ImageEnhance.Brightness(icon).enhance(1 + glow * .32),
                                             master=self)
            self._image_label.configure(image=self._shine)
        if self.kind != "nav":
            skin = _plate(width - 2, height - 2, max(0, radius - 1), face, edge, primary)
            self._plate_photo = ImageTk.PhotoImage(skin, master=self)
            self._canvas.delete("surface")
            self._canvas.create_image(1, 1, anchor="nw", image=self._plate_photo, tags="surface")


def accent_button(parent, text, command, **kw):
    return Button(parent, text, command, kind="primary", **kw)


def ghost_button(parent, text, command, **kw):
    return Button(parent, text, command, **kw)


def entry(parent, **kw):
    kw.setdefault("height", 40)
    field = ctk.CTkEntry(parent, fg_color=theme.BG_INPUT, border_color=theme.BORDER,
                         border_width=1, corner_radius=9, text_color=theme.TEXT,
                         placeholder_text_color=theme.SUBTLE, font=theme.FONT_BODY, **kw)
    field.bind("<FocusIn>", lambda _: field.configure(border_color=theme.ACCENT_EDGE))
    field.bind("<FocusOut>", lambda _: field.configure(border_color=theme.BORDER))
    return field


def combo(parent, placeholder=None, **kw):
    kw.setdefault("height", 40)
    kw.setdefault("values", [])
    field = ctk.CTkComboBox(parent, fg_color=theme.BG_INPUT, border_color=theme.BORDER,
                            border_width=1, corner_radius=9, text_color=theme.TEXT,
                            font=theme.FONT_BODY, dropdown_font=theme.FONT_BODY,
                            button_color=theme.BG_RAISED, button_hover_color=theme.EDGE, **kw)
    if kw.get("state") == "readonly":
        field.bind("<Button-1>", field._clicked)
    field.bind("<Down>", field._clicked)
    if placeholder:
        # A hint is a separate label, never the value of a serial port or a key.
        variable = kw["variable"]
        hint = tk.Label(field._entry, text=placeholder, fg=theme.SUBTLE, bg=theme.BG_INPUT,
                        anchor="w", font=field._apply_font_scaling(theme.FONT_SMALL), bd=0, padx=0)

        def update(*_):
            if variable.get() or field.focus_get() == field._entry:
                hint.place_forget()
            else:
                hint.place(relwidth=1, relheight=1)

        hint.bind("<Button-1>", lambda _: field.focus_set())
        field.bind("<FocusIn>", update)
        field.bind("<FocusOut>", update)
        trace = variable.trace_add("write", update)
        tk.Misc.bind(field, "<Destroy>", lambda _: variable.trace_remove("write", trace), "+")
        update()
    return field


def option(parent, **kw):
    kw.setdefault("height", 38)
    return ctk.CTkOptionMenu(parent, fg_color=theme.BG_INPUT, text_color=theme.TEXT,
                             font=theme.FONT_BODY, dropdown_font=theme.FONT_BODY,
                             button_color=theme.BG_CARD_HOVER, button_hover_color=theme.EDGE,
                             corner_radius=9, **kw)
