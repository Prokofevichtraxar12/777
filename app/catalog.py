"""«Атлас»: локальный каталог и независимый выбор TX и RX."""

import customtkinter as ctk

import devices
import theme
from pages import FlashPage, ProfilesPage, accent_button, card, combo, entry, ghost_button
from pages import h1, muted, title

ALL = "Все производители"
ROLES = {"tx": "Пульты", "rx": "Приёмники"}
PHOTO_PRESETS = {"tx12", "sb_nano"}


def frame(master):
    return ctk.CTkFrame(master, fg_color="transparent")


def rule(master):
    ctk.CTkFrame(master, height=1, corner_radius=0, fg_color=theme.BORDER).pack(
        fill="x", padx=19)


class DevicesPage(ctk.CTkFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        self.devices = devices.catalog(app.repo_root)
        self.selected = {role: next(d for d in self.devices if d.role == role and d.preset)
                         for role in ROLES}
        self.role = "tx"
        self.angle = 0
        self.browser = frame(self)
        self.flash = FlashPage(self, app, self.show_catalog)
        self.browser.pack(fill="both", expand=True)
        top = frame(self.browser)
        top.pack(fill="x", pady=(0, 18))
        title(top, "Каталог устройств").pack(side="left")
        ghost_button(top, "Параметры связи", lambda: app._show("link"),
                     image=theme.icon("settings"), width=198).pack(side="right")

        columns = frame(self.browser)
        columns.pack(fill="both", expand=True)
        columns.grid_rowconfigure(0, weight=1)
        for i, weight in enumerate((1, 2, 1)):
            columns.grid_columnconfigure(i, weight=weight, minsize=344 if i == 1 else 236)
        left, self.details, right = (card(columns) for _ in range(3))
        for i, panel in enumerate((left, self.details, right)):
            panel.grid(row=0, column=i, sticky="nsew", padx=14 if i == 1 else 0)
            panel.configure(width=1)
            panel.pack_propagate(False)
        self._filters(left)
        self._summary(right)
        self.change_role("tx")

    def _filters(self, parent):
        tabs = ctk.CTkFrame(parent, fg_color=theme.BG_APP, corner_radius=9)
        tabs.pack(fill="x", padx=14, pady=(19, 14))
        self.tabs = {}
        for role, text in ROLES.items():
            button = ctk.CTkButton(tabs, text=text, command=lambda r=role: self.change_role(r),
                                   width=1, height=34, hover_color=theme.ACCENT_DIM,
                                   font=theme.FONT_SMALL)
            button.pack(side="left", expand=True, fill="x", padx=3, pady=3)
            self.tabs[role] = button
        self.query = entry(parent, placeholder_text="Поиск по модели")
        self.query.pack(fill="x", padx=14, pady=(0, 10))
        self.query.bind("<KeyRelease>", lambda _: self._results())
        self.query.bind("<<Paste>>", lambda _: self.after_idle(self._results))
        self.vendor = combo(parent, state="readonly", command=lambda _: self._results())
        self.vendor.pack(fill="x", padx=14, pady=(0, 12))
        self.count = muted(parent, "")
        self.count.pack(anchor="w", padx=18)
        self.results = ctk.CTkScrollableFrame(parent, fg_color="transparent", width=1,
                                              scrollbar_button_color=theme.BORDER)
        self.results.pack(fill="both", expand=True, padx=(10, 4), pady=(0, 14))

    def change_role(self, role):
        self.role = role
        self.angle = 0
        for key, tab in self.tabs.items():
            tab.configure(fg_color=theme.BG_CARD if key == role else "transparent",
                          text_color=theme.ACCENT if key == role else theme.TEXT_MUTED)
        if self.query.get():
            self.query.delete(0, "end")
        vendors = sorted({d.vendor for d in self.devices if d.role == role}, key=str.casefold)
        self.vendor.configure(values=[ALL, *vendors])
        self.vendor.set(self.selected[role].vendor)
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
        self.results._parent_canvas.yview_moveto(0)

    def _more(self, start):
        # Don't instantiate hundreds of Tk canvases on every keystroke.
        end = start + 12
        for device in self.rows[start:end]:
            selected = device == self.selected[self.role]
            tile = ctk.CTkFrame(self.results, corner_radius=10,
                                fg_color=theme.BG_CARD_HOVER if selected else theme.BG_CARD,
                                border_color=theme.ACCENT, border_width=int(selected),
                                cursor="hand2")
            tile.pack(fill="x", pady=3)
            icon = ctk.CTkLabel(tile, image=theme.icon(self.role, 25), text="",
                                fg_color=theme.ACCENT_DIM if selected else theme.BG_APP,
                                width=38, height=38, corner_radius=9)
            icon.pack(side="left", padx=(10, 9))
            lines = frame(tile)
            lines.pack(fill="x", expand=True, padx=(0, 6), pady=14)
            text = device.model if self.vendor.get() != ALL else f"{device.vendor} {device.model}"
            name = ctk.CTkLabel(lines, text=text, font=theme.FONT_H2, height=21,
                                justify="left", anchor="w", wraplength=160,
                                text_color=theme.ACCENT if selected else theme.TEXT)
            name.pack(fill="x")
            lines.bind("<Configure>", lambda e, w=name: w.configure(wraplength=max(90, e.width - 4)))
            status = ctk.CTkLabel(lines, height=21, font=(theme.FONT_FAMILY, 12),
                                  text="Профиль доступен" if device.preset else "Только каталог",
                                  text_color=theme.SUCCESS if device.preset else theme.TEXT_MUTED)
            status.pack(anchor="w")
            for widget in (tile, icon, lines, name, status):
                widget.bind("<Button-1>", lambda _, d=device: self.choose(d))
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
        stage = ctk.CTkFrame(self.details, fg_color="#EDF2FA", corner_radius=13, height=1,
                             background_corner_colors=[theme.BG_APP, theme.BG_APP,
                                                       theme.BG_CARD, theme.BG_CARD])
        stage.pack(fill="both", expand=True, padx=2, pady=2)
        stage.pack_propagate(False)
        self.render = ctk.CTkLabel(stage, text="")
        self.render.place(relx=.5, rely=.52, anchor="center")
        badge = "TX  ·  Пульт" if self.role == "tx" else "RX  ·  Приёмник"
        ctk.CTkLabel(stage, text=badge, font=theme.FONT_SMALL, fg_color=theme.ACCENT_DIM,
                     text_color="#274D97", corner_radius=7, padx=11).place(x=16, y=16)
        self.angles = []
        if d.preset in PHOTO_PRESETS and (theme.BRAND / f"{d.role}0.png").is_file():
            ghost_button(stage, "", self._zoom, image=theme.icon("expand"), width=34,
                         height=32).place(relx=1, x=-16, y=16, anchor="ne")
            self.render.configure(cursor="hand2")
            self.render.bind("<Button-1>", lambda _: self._rotate())
            for i in range(3):
                dot = ctk.CTkButton(stage, text="", width=11, height=11, corner_radius=6,
                                    fg_color=theme.ACCENT if i == self.angle else "#B2C2DD",
                                    hover_color=theme.ACCENT_HOVER,
                                    command=lambda n=i: self._rotate(n))
                dot.place(relx=.5, x=(i - 1) * 22, rely=1, y=-16, anchor="center")
                self.angles.append(dot)
        stage.bind("<Configure>", lambda e: self._render(d, e.width, e.height))
        info = frame(self.details)
        info.pack(fill="x", padx=18, pady=(12, 16))
        ctk.CTkLabel(info, text=d.vendor.upper(), text_color=theme.ACCENT,
                     font=(theme.FONT_FAMILY, 12, "bold"), height=21).pack(anchor="w")
        model = h1(info, d.model)
        model.configure(justify="left", wraplength=275)
        model.pack(anchor="w", pady=(0, 9))
        info.bind("<Configure>", lambda e: model.configure(wraplength=max(240, e.width - 8)))
        for label, value in (("Радиомодуль", "Внутренний ELRS" if d.preset == "tx12" else "ELRS"),
                             ("Диапазон", d.band), ("Платформа", d.platform)):
            ctk.CTkFrame(info, fg_color=theme.BORDER, height=1).pack(fill="x")
            line = frame(info)
            line.pack(fill="x", pady=3)
            muted(line, label).pack(side="left")
            ctk.CTkLabel(line, text=value, font=theme.FONT_BODY, text_color=theme.TEXT).pack(side="right")
        if d.preset:
            self._connection(info, d.preset)
        else:
            muted(info, "Нет профиля для записи. Только просмотр.", wraplength=300,
                  justify="left").pack(anchor="w", pady=(10, 0))

    def _render(self, device, width, height):
        size = min(384, int(min(width * .73, height - 52)))
        if size > 15:
            image = theme.image(f"{device.role}{self.angle}", size) if device.preset in PHOTO_PRESETS else None
            self.render.configure(image=image or theme.icon(device.role, min(size, 92)))

    def _rotate(self, index=None):
        self.angle = (self.angle + 1) % 3 if index is None else index
        for i, dot in enumerate(self.angles):
            dot.configure(fg_color=theme.ACCENT if i == self.angle else "#B2C2DD")
        stage = self.render.master
        self._render(self.selected[self.role], stage.winfo_width(), stage.winfo_height())

    def _zoom(self):
        popup = ctk.CTkToplevel(self)
        popup.title(self.selected[self.role].model)
        popup.transient(self.app)
        popup.configure(fg_color=theme.BG_APP)
        image = theme.image(f"{self.role}{self.angle}", 520)
        ctk.CTkLabel(popup, text="", image=image).pack(padx=24, pady=24)
        popup.bind("<Escape>", lambda _: popup.destroy())

    def _connection(self, parent, preset):
        row = frame(parent)
        row.pack(fill="x", pady=(10, 0))
        method = combo(row, values=["UART", "WiFi"], width=96, state="readonly",
                       variable=self.flash.method_vars[preset], command=lambda _: self._detail())
        method.pack(side="left", padx=(0, 9))
        if self.flash.use_wifi(preset):
            entry(row, textvariable=self.flash.addr_vars[preset]).pack(side="left", fill="x", expand=True)
        else:
            port = combo(row, width=100, variable=self.flash.port_vars[preset],
                         values=self.flash.port_boxes[preset].cget("values"))
            port.pack(side="left", fill="x", expand=True)
            ghost_button(row, "", lambda: port.configure(values=self.flash.refresh_ports(preset)),
                         image=theme.icon("refresh"), width=42).pack(side="left", padx=(9, 0))

    def _summary(self, parent):
        h1(parent, "Выбранная пара").pack(anchor="w", padx=17, pady=(18, 6))
        self.pair = {}
        for role in ROLES:
            row = frame(parent)
            row.pack(fill="x", padx=12, pady=9)
            thumb = ctk.CTkLabel(row, text="", width=50, height=52)
            thumb.pack(side="left")
            ghost_button(row, "", lambda r=role: self.change_role(r), image=theme.icon("swap"),
                         width=29, height=30).pack(side="right")
            labels = frame(row)
            labels.pack(side="left", fill="x", expand=True, padx=(6, 2))
            caption = "TX · Пульт" if role == "tx" else "RX · Приёмник"
            muted(labels, caption, height=20).pack(anchor="w")
            name = ctk.CTkLabel(labels, text="", height=22, anchor="w", justify="left",
                                text_color=theme.TEXT, font=theme.FONT_H2)
            name.pack(fill="x")
            for widget in (thumb, name):
                widget.configure(cursor="hand2")
                widget.bind("<Button-1>", lambda _, r=role: self.change_role(r))
            labels.bind("<Configure>", lambda e, w=name: w.configure(wraplength=max(80, e.width - 4)))
            self.pair[role] = (thumb, name)
            rule(parent)
        muted(parent, "  Профиль связи", image=theme.icon("profile", 16), compound="left"
              ).pack(anchor="w", padx=17, pady=(12, 3))
        self.profile = combo(parent, state="readonly", values=[p[0] for p in ProfilesPage.PROFILES],
                             command=self._apply_profile)
        self.profile.pack(fill="x", padx=17)
        muted(parent, "  Ключ привязки", image=theme.icon("key", 16), compound="left"
              ).pack(anchor="w", padx=17, pady=(9, 3))
        self.key = combo(parent, state="readonly", command=self._pick_key)
        self.key.pack(fill="x", padx=17)
        self.hint = muted(parent, "Далее — проверка параметров")
        self.hint.pack(side="bottom", pady=(0, 13))
        self.next = accent_button(parent, "К прошивке   →", self.review, height=45)
        self.next.pack(side="bottom", fill="x", padx=17, pady=(7, 10))
        self.note = muted(parent, "", wraplength=220, justify="center")
        self.note.pack(side="bottom", padx=10)
        parent.bind("<Configure>", self._resize_summary)

    def _resize_summary(self, event):
        if event.height < 535:
            self.hint.pack_forget()
        elif not self.hint.winfo_manager():
            self.hint.pack(side="bottom", before=self.next, pady=(0, 13))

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

    def refresh(self):
        for role, d in self.selected.items():
            thumb, name = self.pair[role]
            preview = theme.image(role + "1", 52) if d.preset in PHOTO_PRESETS else theme.icon(role, 29)
            thumb.configure(image=preview)
            model = f"{d.vendor} {d.model}" if role == "rx" else d.model
            name.configure(text=model if len(model) <= 21 else model[:19] + "…")
        cfg = self.app.cfg
        self.profile.set(next((name for name, _, values in ProfilesPage.PROFILES
                               if all(cfg.get(k) == v for k, v in values.items())),
                              "Свои параметры" if cfg else "Выберите профиль"))
        labels = self.app.vault_key_labels()
        prompt = "Добавить ключ" if self.app.vault.is_open else "Открыть ключи"
        self.key.configure(values=labels or [prompt])
        selected = self.app.pages["link"].key_var.get() if labels else None
        self.key.set(selected if selected in labels else "Выберите ключ" if labels else prompt)
        supported = all(d.preset for d in self.selected.values())
        self.next.configure(state="normal" if supported else "disabled",
                            fg_color=theme.ACCENT if supported else theme.BORDER)
        if not supported:
            self.note.configure(text="Нет профиля прошивки", text_color=theme.WARNING)
        elif selected not in labels:
            self.note.configure(text="Нужен ключ привязки", text_color=theme.WARNING)
        elif cfg.get("binding_label") != selected:
            self.note.configure(text="Сохраните выбор в «Связи»", text_color=theme.WARNING)
        else:
            self.note.configure(text="Профили устройств доступны", text_color=theme.SUCCESS)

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
        self._detail()
        self.refresh()
