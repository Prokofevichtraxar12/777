"""One non-blocking animation clock per Tk application, independent of device I/O."""

import math
import time
import tkinter as tk

from PIL import Image, ImageDraw, ImageTk

import theme


def mix(a, b, amount):
    """Interpolate two theme colours."""
    return "#" + bytes(round(x + (y - x) * amount)
                       for x, y in zip(bytes.fromhex(a[1:]), bytes.fromhex(b[1:]))).hex()


def pulse(now, period=3.6):
    return .5 - .5 * math.cos(now * math.tau / period)


class Motion:
    """Callbacks return True while they need frames. Unmapped pages consume no frames."""

    def __init__(self, root):
        self.root = root
        self.enabled = True
        self._active = {}
        self._scroll_targets = {}
        self._timer = None

    def watch(self, widget, draw):
        # CTk's own bind() targets child labels and canvases, not the widget.
        tk.Misc.bind(widget, "<Map>", lambda _: self.run(widget, draw), "+")
        tk.Misc.bind(widget, "<Unmap>", lambda _: self.stop(widget), "+")
        tk.Misc.bind(widget, "<Destroy>", lambda _: self.stop(widget), "+")

    def run(self, widget, draw):
        if widget.winfo_viewable() and draw(time.perf_counter(), self.enabled):
            self._active[widget] = draw
            self._schedule()
        else:
            self.stop(widget)

    def stop(self, widget):
        self._active.pop(widget, None)
        self._scroll_targets.pop(widget, None)
        if not self._active:
            self._cancel()

    def _cancel(self):
        if self._timer is not None:
            self.root.after_cancel(self._timer)
            self._timer = None

    def _schedule(self):
        if self.enabled and self._active and self._timer is None:
            self._timer = self.root.after(25, self._tick)

    def _tick(self):
        self._timer = None
        now = time.perf_counter()
        for widget, draw in list(self._active.items()):
            if not widget.winfo_exists() or not widget.winfo_viewable() or not draw(now, self.enabled):
                self.stop(widget)
        self._schedule()

    def set_enabled(self, enabled):
        self.enabled = enabled
        self._cancel()
        self._tick()  # settle transitions immediately, even when disabling motion

    def scroll(self, canvas, *, pixels=0, position=None):
        """Combine repeated wheel events without queuing independent timers."""
        first, last = canvas.yview()
        visible = last - first
        if position is None:
            position = self._scroll_targets.get(canvas, first) + pixels * visible / max(1, canvas.winfo_height())
        target = max(0, min(1 - visible, position))
        self._scroll_targets[canvas] = target
        start = time.perf_counter()

        def move(now, animate):
            t = min(1, (now - start) / .24) if animate else 1
            canvas.yview_moveto(target + (first - target) * (1 - t) ** 3)
            return t < 1

        self.run(canvas, move)

    def close(self):
        self.enabled = False
        self._cancel()
        self._active.clear()
        self._scroll_targets.clear()


class Shimmer(tk.Canvas):
    """One segment per real step. A moving glint never indicates a percentage."""

    def __init__(self, parent, background=theme.BG_CARD, height=9):
        super().__init__(parent, bg=background, height=height, width=1, highlightthickness=0)
        self.step = self.total = 0
        self._image = self.create_image(0, 0, anchor="nw")
        self._clock = self._root().motion
        self._clock.watch(self, self._draw)
        self.bind("<Configure>", lambda _: self._draw(time.perf_counter(), self._clock.enabled))

    def set(self, step=0, total=0):
        if (self.step, self.total) != (step, total):
            self.step, self.total = step, total
            self._clock.run(self, self._draw)

    def _draw(self, now, animate):
        if not self.total:
            self.itemconfigure(self._image, image="")
            return False
        w, h = self.winfo_width(), self.winfo_height()
        if w < 2 * self.total or h < 2:
            return True
        strip = Image.new("RGB", (w, h), self.cget("bg"))
        draw = ImageDraw.Draw(strip)
        for index in range(self.total):
            left = round(index * (w + 5) / self.total)
            right = round((index + 1) * (w + 5) / self.total) - 5
            if right <= left:
                continue
            if index + 1 != self.step:
                colour = theme.SUCCESS if index + 1 < self.step else theme.EDGE
                draw.rounded_rectangle((left, 0, right - 1, h - 1), radius=h // 2, fill=colour)
                continue
            length = right - left
            center = (now / 1.85 % 1) * 1.65 - .325 if animate else .5
            shine = Image.new("RGB", (128, 1))
            shine.putdata([(255, 120 + round(111 * v), 32 + round(151 * v)) for v in
                           (math.exp(-((i / 127 - center) / .16) ** 2) for i in range(128))])
            mask = Image.new("L", (length, h))
            ImageDraw.Draw(mask).rounded_rectangle((0, 0, length - 1, h - 1), radius=h // 2, fill=255)
            strip.paste(shine.resize((length, h)), (left, 0), mask)
        self.photo = ImageTk.PhotoImage(strip, master=self)
        self.itemconfigure(self._image, image=self.photo)
        return True
