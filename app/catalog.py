"""Локальный каталог «Зарницы» и независимый выбор TX и RX."""

import tkinter as tk

import customtkinter as ctk

import devices
import theme
from controls import Button, accent_button, card, combo, entry, ghost_button, h1, muted, row, rule, title, wrap
from pages import FlashPage, ProfilesPage
from viewer import ProductViewer

ALL = "Все производители"
ROLES = {"tx": "Передатчики", "rx": "Приёмники"}
PHOTO_PRESETS = {"tx12", "sb_nano"}


def pictogram(device):
    if device.role == "rx":
        return "rx"
    if device.preset == "tx12" or "internal" in device.model.lower():
        return "tx"
    return "module"


class DevicesPage(ctk.CTkFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        self.devices = devices.catalog(app.repo_root)
        self.selected = {role: next(d for d in self.devices if d.role == role and d.preset)
                         for role in ROLES}
        self.role = "tx"
        self.angle = 0
        self.browser = row(self)
        self.flash = FlashPage(self, app, self.show_catalog)
        self.browser.pack(fill="both", expand=True)
        top = row(self.browser)
        top.pack(fill="x", pady=(0, 16))
        title(top, "Каталог устройств").pack(side="left")
        ghost_button(top, "Параметры связи", lambda: app._show("link"),
                     image=theme.icon("settings", 21), width=198, height=40).pack(side="right")

        columns = row(self.browser)
        columns.pack(fill="both", expand=True)
        columns.grid_rowconfigure(0, weight=1)
        for i, (weight, minimum) in enumerate(((2, 238), (7, 354), (2, 260))):
            columns.grid_columnconfigure(i, weight=weight, minsize=round(self._apply_widget_scaling(minimum)))
        self.left, self.details, self.right = (card(columns) for _ in range(3))
        for i, panel in enumerate((self.left, self.details, self.right)):
            panel.grid(row=0, column=i, sticky="nsew", padx=16 if i == 1 else 0)
            panel.configure(width=1)
            panel.pack_propagate(False)
        self._filters(self.left)
        self._summary(self.right)
        self.change_role("tx")

    def _filters(self, parent):
        tabs = ctk.CTkFrame(parent, fg_color=theme.BG_INPUT, corner_radius=11)
        tabs.pack(fill="x", padx=11, pady=(15, 13))
        self.tabs = {}
        for role, text in ROLES.items():
            button = Button(tabs, text, lambda r=role: self.change_role(r), kind="nav",
                            height=35, corner_radius=8, font=(theme.FONT_FAMILY, 13, "bold"))
            button.pack(side="left", expand=True, fill="x", padx=2, pady=3)
            self.tabs[role] = button
        search = ctk.CTkFrame(parent, fg_color=theme.BG_INPUT, border_color=theme.BORDER,
                              border_width=1, corner_radius=10)
        search.pack(fill="x", padx=14, pady=(0, 10))
        lens = ctk.CTkLabel(search, text="", image=theme.icon("search", 17))
        lens.pack(side="left", padx=(12, 6))
        self.query = ctk.CTkEntry(search, placeholder_text="Поиск по модели", width=1,
                                  fg_color=theme.BG_INPUT, border_width=0, height=36,
                                  placeholder_text_color=theme.SUBTLE, font=theme.FONT_BODY)
        self.query.pack(side="left", fill="x", expand=True, padx=(0, 10), pady=2)
        lens.bind("<Button-1>", lambda _: self.query.focus_set())
        self.query.bind("<KeyRelease>", lambda _: self._results())
        self.query.bind("<<Paste>>", lambda _: self.after_idle(self._results))
        self.vendor = combo(parent, state="readonly", command=lambda _: self._results())
        self.vendor.pack(fill="x", padx=14, pady=(0, 14))
        rule(parent, 15)
        self.count = muted(parent, "")
        self.count.pack(anchor="w", padx=18, pady=(9, 5))
        self.results = ctk.CTkScrollableFrame(parent, fg_color=theme.BG_CARD, width=1,
                                              corner_radius=0, scrollbar_button_color=theme.EDGE)
        self.results.pack(fill="both", expand=True, padx=(10, 3), pady=(0, 14))

    def change_role(self, role):
        self.role = role
        self.angle = 0
        for key, tab in self.tabs.items():
            tab.select(key == role)
        if self.query.get():
            self.query.delete(0, "end")
        vendors = {d.display_vendor for d in self.devices if d.role == role}
        self.vendor.configure(values=[ALL, *sorted(vendors, key=str.casefold)])
        self.vendor.set(self.selected[role].display_vendor)
        self._results()
        self._detail()
        self.refresh()

    def _results(self):
        for child in self.results.winfo_children():
            child.destroy()
        vendor = self.vendor.get()
        rows = devices.search(self.devices, self.role, "" if vendor == ALL else vendor,
                              self.query.get())
        self.count.configure(text=f"Найдено: {len(rows)}" if rows else "Нет совпадений")
        selected = self.selected[self.role]
        if selected in rows:
            rows.remove(selected)
            rows.insert(0, selected)
        self.rows = rows
        self._more(0)
        if not rows:
            wrap(muted(self.results, "Измените запрос или выберите другого производителя.",
                       wraplength=180)).pack(fill="x", padx=8, pady=8)
        self.results._parent_canvas.yview_moveto(0)

    def _more(self, start):
        # Don't instantiate hundreds of Tk canvases on every keystroke.
        end = start + 12
        for device in self.rows[start:end]:
            selected = device == self.selected[self.role]
            tile = ctk.CTkFrame(self.results, corner_radius=11,
                                fg_color=theme.ACCENT_DIM if selected else theme.BG_CARD,
                                border_color=theme.ACCENT_EDGE, border_width=int(selected),
                                cursor="hand2")
            tile.pack(fill="x", pady=2)
            icon = ctk.CTkLabel(tile, image=theme.icon(pictogram(device), 32), text="",
                                width=38, height=40)
            icon.pack(side="left", padx=(7, 8))
            if selected:
                mark = ctk.CTkLabel(tile, text="", image=theme.icon("check", 18))
                mark.pack(side="right", padx=(0, 11))
                mark.bind("<Button-1>", lambda _, d=device: self.choose(d))
            lines = row(tile)
            lines.pack(fill="x", expand=True, padx=(0, 4), pady=10)
            text = device.display_model
            if self.vendor.get() == ALL:
                text = f"{device.display_vendor} {text}"
            name = wrap(ctk.CTkLabel(lines, text=text, font=theme.FONT_H2, height=21,
                                     wraplength=155, text_color=theme.ACCENT_HOVER if selected else theme.TEXT))
            name.pack(fill="x")
            status = ctk.CTkLabel(lines, height=19, font=(theme.FONT_FAMILY, 12),
                                  text="Есть профиль" if device.preset else "Только каталог",
                                  text_color=theme.SUCCESS if device.preset else theme.SUBTLE)
            status.pack(anchor="w")
            for widget in (tile, icon, lines, name, status):
                widget.bind("<Button-1>", lambda _, d=device: self.choose(d))
            if not selected:
                tk.Misc.bind(tile, "<Enter>", lambda _, t=tile: t.configure(fg_color=theme.BG_CARD_HOVER))
                tk.Misc.bind(tile, "<Leave>", lambda _, t=tile: t.configure(fg_color=theme.BG_CARD))
        if end < len(self.rows):
            more = ghost_button(self.results, "Показать ещё", None)

            def show_more():
                more.destroy()
                self._more(end)

            more.configure(command=show_more)
            more.pack(fill="x", pady=6)

    def choose(self, device):
        if self.app._running or device.role != self.role:
            return
        self.selected[self.role] = device
        self.angle = 0
        self._detail()
        self.refresh()
        self._results()

    def _detail(self):
        for child in self.details.winfo_children():
            child.destroy()
        d = self.selected[self.role]
        info = row(self.details)
        info.pack(side="bottom", fill="x", padx=20, pady=(14, 19))
        heading = row(info)
        heading.pack(fill="x")
        badge = "TX  ·  Передатчик" if d.role == "tx" else "RX  ·  Приёмник"
        ctk.CTkLabel(heading, text=badge, font=theme.FONT_SMALL, fg_color=theme.BG_CARD_HOVER,
                     text_color=theme.TEXT_MUTED, corner_radius=7, padx=10).pack(side="right")
        names = row(heading)
        names.pack(fill="x", expand=True, padx=(0, 6))
        wrap(ctk.CTkLabel(names, text=d.display_vendor.upper(), text_color=theme.ACCENT,
                          font=theme.FONT_CAPTION, height=19)).pack(fill="x")
        self.model = wrap(ctk.CTkLabel(names, text=d.display_model, text_color=theme.TEXT,
                                      font=(theme.FONT_FAMILY, 25, "bold"), wraplength=300))
        self.model.pack(fill="x")
        rule(info, pady=12)
        specs = row(info)
        specs.pack(fill="x")
        radio = {"tx12": "Внутренний ELRS", "micro1w": "Внешний ELRS"}.get(d.preset, "ELRS")
        self.specs = [(muted(specs, label, anchor="w"),
                       ctk.CTkLabel(specs, text=value, font=theme.FONT_BODY, height=23,
                                    text_color=theme.TEXT, anchor="w"))
                      for label, value in (("Радиомодуль", radio), ("Диапазон", d.band),
                                           ("Платформа", d.platform))]
        self._narrow = None
        tk.Misc.bind(info, "<Configure>", self._resize_specs, "+")
        self._resize_specs()
        if d.preset:
            self.connect = row(info)
            self.connect.pack(fill="x", pady=(15, 0))
            self._connection(d.preset)
        else:
            wrap(muted(info, "Только просмотр. Для записи нет профиля.",
                       wraplength=270)).pack(fill="x", pady=(12, 0))
        tk.Frame(self.details, height=1, bg=theme.BORDER).pack(side="bottom", fill="x", padx=2)
        self.viewer = ProductViewer(self.details, d.role if d.preset in PHOTO_PRESETS else None,
                                    pictogram(d), angle=self.angle, on_change=self._set_angle,
                                    expand=self._zoom)
        self.viewer.pack(side="top", fill="both", expand=True, padx=2, pady=(2, 0))

    def _resize_specs(self, event=None):
        narrow = self._reverse_widget_scaling(event.width) < 450 if event else True
        if self._narrow == narrow:
            return
        self._narrow = narrow
        self.model.configure(font=(theme.FONT_FAMILY, 20 if narrow else 25, "bold"))
        for i, (label, value) in enumerate(self.specs):
            label.master.grid_columnconfigure(i, weight=1 if not narrow or i == 0 else 0)
            label.grid(row=i if narrow else 0, column=0 if narrow else i, sticky="w")
            value.grid(row=i if narrow else 1, column=1 if narrow else i, sticky="e" if narrow else "w")

    def _set_angle(self, index):
        self.angle = index

    def _rotate(self, index=None):
        self.viewer.rotate(self.angle + 1 if index is None else index)

    def _zoom(self):
        popup = ctk.CTkToplevel(self)
        device = self.selected[self.role]
        popup.title(f"{device.display_vendor} {device.display_model} · 3D-обзор")
        popup.transient(self.app)
        popup.configure(fg_color=theme.BG_CARD)
        w = min(950, self.app._reverse_window_scaling(self.app.winfo_width()) - 80)
        h = min(720, self.app._reverse_window_scaling(self.app.winfo_height()) - 90)
        x = self.app.winfo_rootx() + (self.app.winfo_width() - self.app._apply_window_scaling(w)) // 2
        y = self.app.winfo_rooty() + (self.app.winfo_height() - self.app._apply_window_scaling(h)) // 2
        popup.geometry(f"{w}x{h}+{x}+{y}")
        popup.minsize(420, 330)
        frame = card(popup)
        frame.pack(fill="both", expand=True)
        viewer = ProductViewer(frame, device.role, pictogram(device), self.angle, close=popup.destroy)
        viewer.pack(fill="both", expand=True, padx=2, pady=2)
        viewer.focus_set()
        popup.bind("<Escape>", lambda _: popup.destroy())
        return popup

    def _connection(self, preset):
        method = combo(self.connect, values=["UART", "Wi-Fi"], width=91, state="readonly",
                       variable=self.flash.method_vars[preset], command=lambda _: self._sync_connection(preset))
        method.pack(side="left", padx=(0, 8))
        self.wifi, self.uart = row(self.connect), row(self.connect)
        muted(self.wifi, "IP").pack(side="left", padx=6)
        entry(self.wifi, textvariable=self.flash.addr_vars[preset]).pack(side="left", fill="x", expand=True)
        self.port = combo(self.uart, width=100, variable=self.flash.port_vars[preset], placeholder="Порт UART")
        ghost_button(self.uart, "", lambda: self.port.configure(values=self.flash.refresh_ports(preset)),
                     image=theme.icon("refresh", 18), width=42, height=40).pack(side="right", padx=(8, 0))
        self.port.pack(side="left", fill="x", expand=True)
        self._sync_connection(preset)

    def _sync_connection(self, preset):
        self.port.configure(values=self.flash.port_boxes[preset].cget("values"))
        visible, hidden = (self.wifi, self.uart) if self.flash.use_wifi(preset) else (self.uart, self.wifi)
        hidden.pack_forget()
        visible.pack(side="left", fill="x", expand=True)

    def _summary(self, parent):
        h1(parent, "Выбранная пара", "link").pack(anchor="w", padx=17, pady=(17, 10))
        self.next = accent_button(parent, "К прошивке", self.review, height=48, breathe=True,
                                  image=theme.icon("arrow", 19), compound="right",
                                  font=(theme.FONT_FAMILY, 16, "bold"))
        self.next.pack(side="bottom", fill="x", padx=17, pady=(11, 18))
        self.note = ctk.CTkLabel(parent, text="", wraplength=210, justify="center", font=theme.FONT_SMALL,
                                  corner_radius=9, height=34)
        self.note.pack(side="bottom", fill="x", padx=17)
        self.pair = {}
        self.pair_rows = []
        for role in ROLES:
            item = ctk.CTkFrame(parent, fg_color=theme.BG_INPUT, corner_radius=12,
                                border_width=1, border_color=theme.BORDER)
            item.pack(fill="x", padx=15, pady=6)
            self.pair_rows.append(item)
            thumb = ctk.CTkLabel(item, text="", width=54, height=54)
            thumb.pack(side="left", padx=(8, 2), pady=12)
            ghost_button(item, "", lambda r=role: self.change_role(r), image=theme.icon("swap", 17),
                         width=32, height=32, corner_radius=8).pack(side="right", padx=(3, 10))
            labels = row(item)
            labels.pack(side="left", fill="x", expand=True, padx=(6, 2), pady=7)
            caption = "TX  ·  Передатчик" if role == "tx" else "RX  ·  Приёмник"
            muted(labels, caption, height=21).pack(anchor="w")
            name = wrap(ctk.CTkLabel(labels, text="", height=21, wraplength=145,
                                     text_color=theme.TEXT, font=theme.FONT_H2))
            name.pack(fill="x")
            for widget in (thumb, name):
                widget.configure(cursor="hand2")
                widget.bind("<Button-1>", lambda _, r=role: self.change_role(r))
            self.pair[role] = (thumb, name)
        rule(parent, 17, (10, 0))
        self.profile_label = muted(parent, "  Профиль связи", image=theme.icon("profile", 18), compound="left")
        self.profile_label.pack(anchor="w", padx=17, pady=(17, 6))
        self.profile = combo(parent, state="readonly", values=[p[0] for p in ProfilesPage.PROFILES],
                             command=self._apply_profile)
        self.profile.pack(fill="x", padx=17)
        self.key_label = muted(parent, "  Ключ привязки", image=theme.icon("key", 18), compound="left")
        self.key_label.pack(anchor="w", padx=17, pady=(17, 6))
        self.key = combo(parent, state="readonly", command=self._pick_key)
        self.key.pack(fill="x", padx=17)
        self._short = None
        tk.Misc.bind(parent, "<Configure>", self._resize_summary, "+")

    def _resize_summary(self, event):
        short = self._reverse_widget_scaling(event.height) < 550
        if short == self._short:
            return
        self._short = short
        for item, (thumb, name) in zip(self.pair_rows, self.pair.values()):
            item.pack_configure(pady=3 if short else 6)
            thumb.pack_configure(pady=2 if short else 12)
            name.master.pack_configure(pady=3 if short else 7)
        for label in (self.profile_label, self.key_label):
            label.pack_configure(pady=(6, 3) if short else (17, 6))
        for box in (self.profile, self.key):
            box.configure(height=34 if short else 40)
        self.next.configure(height=40 if short else 48)
        self.note.configure(height=23 if short else 40)
        self._refresh_thumbnails()

    def _apply_profile(self, name):
        for label, _, values in ProfilesPage.PROFILES:
            if name == label:
                self.app.apply_profile(values)
                break

    def _pick_key(self, label):
        if self.app.vault_key_labels():
            link = self.app.pages["link"]
            link.key_var.set(label)
            link._key_picked(label)
            self.app._show("link")
        else:
            self.app._show("vault")

    def _refresh_thumbnails(self):
        for role, d in self.selected.items():
            thumb, name = self.pair[role]
            preview = (theme.image(role + "1", 51 if self._short else 72) if d.preset in PHOTO_PRESETS
                       else theme.icon(pictogram(d), 36 if self._short else 49))
            thumb.configure(image=preview)
            model = f"{d.display_vendor} {d.display_model}" if d.preset else d.display_model
            name.configure(text=model if len(model) <= 24 else model[:22].rstrip() + "…")

    def refresh(self):
        self._refresh_thumbnails()
        cfg = self.app.cfg
        self.profile.set(next((name for name, _, values in ProfilesPage.PROFILES
                               if all(cfg.get(k) == v for k, v in values.items())),
                              "Свои параметры" if cfg else "Выберите профиль"))
        labels = self.app.vault_key_labels()
        prompt = "Добавить ключ" if self.app.vault.is_open else "Открыть хранилище"
        self.key.configure(values=labels or [prompt])
        selected = self.app.pages["link"].key_var.get() if labels else None
        self.key.set(selected if selected in labels else "Выберите ключ" if labels else prompt)
        supported = all(d.preset for d in self.selected.values())
        self.next.configure(state="normal" if supported else "disabled",
                            image=theme.icon("arrow", 19) if supported else None)
        self.next.breathe(supported)
        self.note.configure(fg_color=theme.ACCENT_DIM, text_color=theme.WARNING)
        if not supported:
            self.note.configure(text="Нет профиля для записи")
        elif selected not in labels:
            self.note.configure(text="Для записи нужен ключ")
        elif cfg.get("binding_label") != selected:
            self.note.configure(text="Сохраните выбор в «Связи»")
        else:
            self.note.configure(text="Ключ привязки выбран", text_color=theme.SUCCESS, fg_color="#1B352D")

    def selected_pair(self):
        return self.selected["tx"].preset, self.selected["rx"].preset

    def review(self):
        pair = self.selected_pair()
        if not all(pair):
            return
        self.browser.pack_forget()
        self.flash.show_pair(pair)
        self.flash.pack(fill="both", expand=True)

    def show_catalog(self):
        self.flash.pack_forget()
        self.browser.pack(fill="both", expand=True)
        if self.selected[self.role].preset:
            self._sync_connection(self.selected[self.role].preset)
        self.refresh()
