"""Product stage for the existing three views of each illustrated device."""

import math
import time
import tkinter as tk
from functools import lru_cache

from PIL import Image, ImageDraw, ImageTk

import theme


@lru_cache(maxsize=4)
def _backdrop(w, h):
    source = theme._source("studio")
    bg = Image.new("RGB", (w, h), theme.BG_INPUT)
    if source:
        # Keep the dial round even on short, wide windows. Extend the far
        # edges instead of stretching the centre of the illustration.
        width = min(round(1.75 * h), max(w, round(1.28 * h)))
        x = (w - width) // 2
        texture = source.convert("RGB").resize((width, h), Image.Resampling.BILINEAR)
        if x > 0:
            bg.paste(texture.crop((0, 0, 1, h)).resize((x, h)), (0, 0))
        if w > x + width:
            bg.paste(texture.crop((width - 1, 0, width, h)).resize((w - x - width, h)), (x + width, 0))
        bg.paste(texture, (x, 0))
    corners = Image.new("L", (w, h))
    ImageDraw.Draw(corners).rounded_rectangle((0, 0, w - 1, h + 20), radius=15, fill=255)
    bg.putalpha(corners)
    return bg


@lru_cache(maxsize=24)
def _control(icon, size, hover):
    scale = 3
    n = size * scale
    image = Image.new("RGBA", (n, n))
    draw = ImageDraw.Draw(image)
    draw.ellipse((2, 2, n - 3, n - 3), fill=(43, 46, 52, 222) if hover else (20, 22, 27, 192),
                 outline=theme.ACCENT if hover else "#4B4E55", width=scale)
    if icon in ("prev", "next"):
        dx = n * .08 * (1 if icon == "prev" else -1)
        cx = n * .5
        draw.line([(cx + dx, n * .35), (cx - dx, n * .5), (cx + dx, n * .65)],
                  fill=theme.TEXT, width=scale * 2, joint="curve")
    else:
        symbol = theme._source(icon + "-icon")
        if symbol:
            side = round(.42 * n)
            image.alpha_composite(symbol.resize((side, side), Image.Resampling.LANCZOS),
                                  ((n - side) // 2, (n - side) // 2))
    return image.resize((size, size), Image.Resampling.LANCZOS)


class ProductViewer(tk.Canvas):
    """Move canvas sprites at idle; only resample when size or viewpoint changes."""

    def __init__(self, parent, model, fallback, angle=0, on_change=None, expand=None, close=None):
        super().__init__(parent, width=1, height=1, bg=theme.BG_APP, highlightthickness=0,
                         takefocus=bool(model), cursor="hand2" if model else "")
        self.model = model
        self.fallback = fallback
        self.angle = angle
        self._change = on_change
        self._action = close or expand
        self._action_icon = "close" if close else "expand"
        self._clock = self._root().motion
        self._clock.watch(self, self._frame)
        self._bg = self.create_image(0, 0, anchor="nw")
        self._sprite = self.create_image(0, 0)
        self._buttons = {}
        self._photos = {}
        self._hover = None
        self._slide = None
        self._size = (0, 0)
        self._x = self._y = self._dx = self._dy = 0
        self._last = time.perf_counter()
        self.bind("<Configure>", self._resize)
        self.bind("<Motion>", self._move)
        self.bind("<Leave>", self._leave)
        self.bind("<Button-1>", self._click)
        self.bind("<Left>", lambda _: self.rotate(self.angle - 1))
        self.bind("<Right>", lambda _: self.rotate(self.angle + 1))
        self.bind("<space>", lambda _: self.rotate(self.angle + 1))
        self.bind("<Return>", lambda _: self._action and self._action())

    def _resize(self, event):
        w, h = event.width, event.height
        if w < 40 or h < 40 or (w, h) == self._size:
            return
        self._size = w, h
        self._slide = None
        self._photos.clear()
        self._hover = None
        self._background = ImageTk.PhotoImage(_backdrop(w, h), master=self)
        self.itemconfigure(self._bg, image=self._background)
        self._show_image(self.angle)
        self.delete("controls")
        self._buttons.clear()
        if self.model:
            scale = self.master._get_widget_scaling()
            size = round(min(42 * scale, w * .1, h * .17))
            for key, x, y in (("prev", size, .47 * h), ("next", w - size, .47 * h),
                              (self._action_icon, w - size, size)):
                item = self.create_image(x, y, tags="controls")
                for over in (False, True):
                    self._photos[key, over] = ImageTk.PhotoImage(_control(key, size, over), master=self)
                self.itemconfigure(item, image=self._photos[key, False])
                self._buttons[key] = item, x, y, size * .6
            if w > 415 * scale and h > 260 * scale:
                icon = theme._source("cube-icon")
                if icon:
                    edge = round(18 * scale)
                    self._photos["cube"] = ImageTk.PhotoImage(icon.resize((edge, edge)), master=self)
                    self.create_image(28 * scale, size, image=self._photos["cube"], tags="controls")
                self.create_text(44 * scale, size, text="3D-обзор", fill=theme.TEXT_MUTED, anchor="w",
                                 font=(theme.FONT_FAMILY, -round(13 * scale)), tags="controls")
            self._dots()
        self._frame(time.perf_counter(), self._clock.enabled)

    def _show_image(self, angle):
        w, h = self._size
        if angle not in self._photos:
            source = theme._source(f"{self.model}{angle}") if self.model else None
            source = source or theme._source(self.fallback + "-icon")
            if source is None:
                return
            width = min(w * .69, h * 1.05) if self.model else min(w * .42, h * .5)
            height = h * (.85 if self.model else .5)
            ratio = min(width / source.width, height / source.height)
            sprite = source.resize((round(source.width * ratio), round(source.height * ratio)),
                                   Image.Resampling.LANCZOS)
            self._photos[angle] = sprite, ImageTk.PhotoImage(sprite, master=self)
        self.itemconfigure(self._sprite, image=self._photos[angle][1])

    def _dots(self):
        self.delete("dots")
        w, h = self._size
        s = self.master._get_widget_scaling()
        y = h - min(16 * s, .047 * h)
        for i in range(3):
            x = w * .5 + (i - 1) * 29 * s
            active = i == self.angle
            r = 8 * s if active else 1
            self.create_line(x - r, y, x + r, y, width=6 * s, capstyle="round",
                             fill=theme.ACCENT if active else "#78808C", tags="dots")

    def _hit(self, event):
        for name, (_, x, y, r) in self._buttons.items():
            if math.hypot(event.x - x, event.y - y) <= r:
                return name
        return None

    def _highlight(self, name):
        if self._hover != name:
            for key, (item, *_) in self._buttons.items():
                self.itemconfigure(item, image=self._photos[key, key == name])
            self._hover = name

    def _move(self, event):
        w, h = self._size
        if w and h:
            self._dx = (event.x / w - .5) * 18
            self._dy = (event.y / h - .5) * 12
            self._highlight(self._hit(event))

    def _leave(self, _):
        self._dx = self._dy = 0
        self._highlight(None)

    def _click(self, event):
        if not self.model:
            return
        self.focus_set()
        hit = self._hit(event)
        if hit == self._action_icon and self._action:
            self._action()
            return
        w, h = self._size
        offset = (event.x - w * .5) / (29 * self.master._get_widget_scaling())
        if event.y > .91 * h and abs(offset) < 1.5:
            self.rotate(1 + round(offset))
        else:
            self.rotate(self.angle + (-1 if hit == "prev" else 1))

    def rotate(self, angle):
        if not self.model or angle % 3 == self.angle:
            return
        previous, self.angle = self.angle, angle % 3
        if self._change:
            self._change(self.angle)
        if self._size[0]:
            self._dots()
            if self._clock.enabled and self.winfo_viewable():
                sign = 1 if (self.angle - previous) % 3 == 1 else -1
                self._slide = time.perf_counter(), previous, sign
            else:
                self._slide = None
                self._show_image(self.angle)

    def _frame(self, now, animate):
        w, h = self._size
        if not w:
            return True
        ease = min(1, (now - self._last) * 7)
        self._last = now
        self._x += (self._dx - self._x) * ease
        self._y += (self._dy - self._y) * ease
        x = w * .5
        y = h * (.45 if self.model else .48)
        if animate:
            x += self._x
            y += self._y + min(5, h * .012) * math.sin(now * math.tau / 6)
        if self._slide:
            start, previous, direction = self._slide
            t = (now - start) / .53 if animate else 1
            if t >= 1:
                self._slide = None
                self._show_image(self.angle)
                self._transition = None
            else:
                # Fade through shadow between the discrete product renders.
                angle = previous if t < .5 else self.angle
                if angle not in self._photos:
                    self._show_image(angle)
                if angle in self._photos:
                    sprite = self._photos[angle][0]
                    depth = math.sin(t * math.pi) ** 2
                    x -= direction * (1 if t < .5 else -1) * depth * w * .07
                    dimmed = sprite.copy()
                    dimmed.putalpha(sprite.getchannel("A").point(lambda v: v * (1 - .89 * depth)))
                    self._transition = ImageTk.PhotoImage(dimmed, master=self)
                    self.itemconfigure(self._sprite, image=self._transition)
        self.coords(self._sprite, round(x), round(y))
        return True
