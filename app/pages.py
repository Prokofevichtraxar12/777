"""Страницы приложения «Зарница»: прошивка, параметры связи, ключи, профили, консоль."""

import secrets
import time
import tkinter as tk
from tkinter import messagebox, simpledialog

import customtkinter as ctk

import theme
from config_gen import BIND_RATES, GRID_MIN, GRID_MAX, TX_POWER_LIMIT
from controls import LogBox, accent_button, card, combo, entry, ghost_button, h1, h2, muted, option, rule, title, wrap
from devices import DEVICES, DEVICE_ORDER, TRANSMITTERS
from backend import list_ports
from vault import VaultError


def number(parent, var, low, high, width=72, step=1):
    """Step buttons and arrow keys edit the same IntVar as direct keyboard input."""
    box = ctk.CTkFrame(parent, fg_color=theme.BG_INPUT, border_color=theme.BORDER,
                       border_width=1, corner_radius=9)
    field = ctk.CTkEntry(box, textvariable=var, height=32, width=width, justify="center",
                         border_width=0, fg_color=theme.BG_INPUT, text_color=theme.TEXT, font=theme.FONT_BODY)

    def change(delta):
        try:
            value = var.get()
        except tk.TclError:
            field.focus_set()
            field.bell()
            return
        var.set(max(low, min(high, value + delta)))

    for sign, delta, side, key in (("−", -step, "left", "<Down>"), ("+", step, "right", "<Up>")):
        ghost_button(box, sign, lambda d=delta: change(d), width=28, height=30, corner_radius=6,
                     border_spacing=2, font=(theme.FONT_FAMILY, 16)).pack(side=side, padx=3, pady=3)
        field.bind(key, lambda _, d=delta: change(d))
    field.pack(fill="x", expand=True)
    return box


def labeled_spin(parent, label, var, from_, to):
    row = ctk.CTkFrame(parent, fg_color="transparent")
    number(row, var, from_, to).pack(side="right")
    wrap(ctk.CTkLabel(row, text=label, font=theme.FONT_BODY, text_color=theme.TEXT,
                      wraplength=310)).pack(side="left", fill="x", expand=True, padx=(0, 12))
    return row


def columns(parent, *, threshold=1080, pady=0):
    """Stack the same fields when the page is too narrow, retaining their values."""
    outer = ctk.CTkFrame(parent, fg_color="transparent")
    outer.pack(fill="x", padx=theme.PAD, pady=pady)
    left, right = (ctk.CTkFrame(outer, fg_color="transparent") for _ in range(2))
    previous = None

    def arrange(event):
        nonlocal previous
        wide = outer._reverse_widget_scaling(event.width) >= threshold
        if wide == previous:
            return
        previous = wide
        outer.grid_columnconfigure(0, weight=1, uniform="column")
        outer.grid_columnconfigure(1, weight=int(wide), uniform="column" if wide else "")
        left.grid(row=0, column=0, sticky="new", padx=(0, 16 if wide else 0))
        right.grid(row=0 if wide else 1, column=int(wide), sticky="new",
                   padx=(16 if wide else 0, 0), pady=(0 if wide else 14, 0))

    tk.Misc.bind(outer, "<Configure>", arrange, "+")
    return left, right


def paragraph(parent, text, *, color=theme.TEXT_MUTED, pady=0, padx=0):
    label = wrap(ctk.CTkLabel(parent, text=text, text_color=color, font=theme.FONT_BODY,
                              wraplength=550, height=22))
    label.pack(fill="x", padx=padx, pady=pady)
    return label


MASK = "••••••••"


class FlashPage(ctk.CTkScrollableFrame):
    """Проверка перед записью. Настройки подключения общие с каталогом."""

    def __init__(self, master, app, back):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        self.port_vars = {}
        self.port_boxes = {}
        self.method_vars = {}
        self.addr_vars = {}
        self.addr_entries = {}
        self.erase_vars = {}
        self.cards = {}
        self._endpoints = {}
        self._wide = None
        self._pair = ()

        top = ctk.CTkFrame(self, fg_color="transparent")
        top.pack(fill="x", pady=(0, 16))
        ghost_button(top, "В каталог", back, image=theme.icon("back", 18), width=144).pack(side="right")
        title(top, "Проверка перед прошивкой").pack(side="left")
        pair = card(self)
        pair.pack(fill="x", pady=(0, 16))
        bar = ctk.CTkFrame(pair, fg_color="transparent")
        bar.pack(fill="x", padx=theme.PAD, pady=(18, 9))
        h1(bar, "Прошивка пары TX + RX", "link").pack(side="left")
        accent_button(bar, "Собрать и прошить пару", self.flash_pair, width=238).pack(side="right")
        paragraph(pair, "Снимите винты и отключите исполнительные устройства. Проверьте модель каждой платы.",
                  color=theme.WARNING, padx=theme.PAD)
        paragraph(pair, "Выберите один ключ для TX и RX и сохраните параметры связи. Для записи файлов .znfw "
                  "нужна та же запись хранилища. Предпочтителен UART: по Wi-Fi образ передаётся по открытому "
                  "HTTP. Память платы не шифруется. Состояние радиоканала смотрите в Lua → TX crypto.",
                  padx=theme.PAD, pady=(5, 8))
        resets = ctk.CTkFrame(pair, fg_color="transparent")
        resets.pack(fill="x", padx=theme.PAD, pady=(0, 18))
        ghost_button(resets, "Стереть TX по Wi‑Fi", lambda: self._wifi_reset(0),
                     width=220).pack(side="left")
        ghost_button(resets, "Стереть RX по Wi‑Fi", lambda: self._wifi_reset(1),
                     width=220).pack(side="left", padx=(8, 0))
        self.boards = ctk.CTkFrame(self, fg_color="transparent")
        self.boards.pack(fill="x")
        tk.Misc.bind(self.boards, "<Configure>", self._arrange, "+")
        for preset in DEVICE_ORDER:
            self._device_card(preset)

    def show_pair(self, pair):
        for frame in self.cards.values():
            frame.grid_forget()
        self._pair = pair
        for key in pair:
            self._sync_method(key)
        self._wide = None
        self._arrange()
        self._parent_canvas.yview_moveto(0)

    def _arrange(self, event=None):
        wide = self._reverse_widget_scaling(event.width if event else self.boards.winfo_width()) >= 1150
        if wide == self._wide:
            return
        self._wide = wide
        self.boards.grid_columnconfigure(0, weight=1, uniform="board")
        self.boards.grid_columnconfigure(1, weight=int(wide), uniform="board" if wide else "")
        for i, key in enumerate(self._pair):
            self.cards[key].grid(row=0 if wide else i, column=i if wide else 0, sticky="nsew",
                                 padx=(8 * i, 8 * (1 - i)) if wide else 0, pady=(0, 16))

    def _device_card(self, preset):
        dev = DEVICES[preset]
        frame = card(self.boards)
        self.cards[preset] = frame

        top = ctk.CTkFrame(frame, fg_color="transparent")
        top.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 6))
        role = "tx" if preset in TRANSMITTERS else "rx"
        icon = theme.image(role + "1", 74) if preset in ("tx12", "sb_nano") else theme.icon(
            "module" if role == "tx" else "rx", 51)
        ctk.CTkLabel(top, text="", image=icon, width=74, height=62).pack(side="left", padx=(0, 14))
        name = ctk.CTkFrame(top, fg_color="transparent")
        name.pack(fill="x", expand=True)
        ctk.CTkLabel(name, text=dev["role"], text_color=theme.ACCENT, font=theme.FONT_SMALL,
                     height=21).pack(anchor="w")
        h1(name, dev["name"]).pack(anchor="w")
        muted(name, dev["chip"]).pack(anchor="w")
        notes = {"tx12": "Обновляется только внутренний модуль ELRS, не система EdgeTX.",
                 "micro1w": "Только для внешнего модуля Micro TX версии 2,4 ГГц, 1 Вт."}
        description = paragraph(frame, notes.get(preset, "У двух Nano разные настройки питания и мощности. "
                                                         "Не меняйте их образы местами."),
                                padx=theme.PAD, pady=(6, 10))
        description.configure(height=42, anchor="nw")
        rule(frame, theme.PAD)

        row = ctk.CTkFrame(frame, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD, pady=(16, 10))
        self.method_vars[preset] = tk.StringVar(value="UART")
        seg = ctk.CTkSegmentedButton(row, values=["UART", "Wi-Fi"],
                                     variable=self.method_vars[preset], height=40, width=152,
                                     font=theme.FONT_H2, corner_radius=9, fg_color=theme.BG_INPUT,
                                     selected_color="#824620", selected_hover_color=theme.ACCENT_EDGE,
                                     unselected_color=theme.BG_INPUT, unselected_hover_color=theme.BG_CARD_HOVER,
                                     text_color=theme.TEXT,
                                     command=lambda _v, p=preset: self._sync_method(p))
        seg.pack(side="left")

        uart, wifi = (ctk.CTkFrame(row, fg_color="transparent") for _ in range(2))
        self.port_vars[preset] = tk.StringVar(value="")
        port_box = combo(uart, values=list_ports(), variable=self.port_vars[preset],
                         placeholder="Выберите порт", width=150)
        ghost_button(uart, "Обновить", lambda p=preset: self.refresh_ports(p),
                     image=theme.icon("refresh", 17), width=124).pack(side="right", padx=(9, 0))
        port_box.pack(side="left", fill="x", expand=True)
        self.port_boxes[preset] = port_box

        self.addr_vars[preset] = tk.StringVar(value="10.0.0.1")
        addr_entry = entry(wifi, textvariable=self.addr_vars[preset], width=155)
        muted(wifi, "IP-адрес").pack(side="left", padx=(0, 8))
        addr_entry.pack(side="left", fill="x", expand=True)
        self.addr_entries[preset] = addr_entry

        self.erase_vars[preset] = tk.BooleanVar(value=False)
        detail = ctk.CTkFrame(frame, fg_color="transparent", height=30)
        detail.pack(fill="x", padx=theme.PAD, pady=(3, 16))
        erase = ctk.CTkCheckBox(detail, text="Полное стирание памяти", variable=self.erase_vars[preset],
                                checkbox_width=20, checkbox_height=20, font=theme.FONT_SMALL)
        hint = muted(detail, dev["wifi_hint"], height=24)
        self._endpoints[preset] = ((uart, erase), (wifi, hint))

        btns = ctk.CTkFrame(frame, fg_color="transparent")
        btns.pack(side="bottom", fill="x", padx=theme.PAD, pady=(0, theme.PAD))
        ghost_button(btns, "Собрать", lambda p=preset: self.app.build(p),
                     width=115).pack(side="left", fill="x", expand=True)
        ghost_button(btns, "Прошить", lambda p=preset: self.app.flash(p, self),
                     image=theme.icon("upload", 16), width=126).pack(side="left", padx=8, fill="x", expand=True)
        ghost_button(btns, "Собрать и прошить",
                     lambda p=preset: self.app.build_and_flash(p, self),
                     width=180).pack(side="left", fill="x", expand=True)
        self._sync_method(preset)

    def _sync_method(self, preset):
        wifi = self.use_wifi(preset)
        uart_controls, wifi_controls = self._endpoints[preset]
        show, hide = (wifi_controls, uart_controls) if wifi else (uart_controls, wifi_controls)
        for control in hide:
            control.pack_forget()
        show[0].pack(side="left", padx=(12, 0), fill="x", expand=True)
        show[1].pack(anchor="w")
        self.addr_entries[preset].configure(state="normal" if wifi else "disabled")

    def refresh_ports(self, preset):
        ports = list_ports()
        self.port_boxes[preset].configure(values=ports)
        if self.port_vars[preset].get() not in ports:
            self.port_vars[preset].set(ports[0] if len(ports) == 1 else "")
        return ports

    def selected_port(self, preset):
        return self.port_vars[preset].get().strip()

    def use_wifi(self, preset):
        return self.method_vars[preset].get() in ("WiFi", "Wi-Fi")

    def address(self, preset):
        return self.addr_vars[preset].get().strip() or "10.0.0.1"

    def erase(self, preset):
        return self.erase_vars[preset].get()

    def flash_pair(self):
        self.app.flash_pair(self)

    def _wifi_reset(self, index):
        if index >= len(self._pair):
            return
        self.app.reset_wifi(self._pair[index])


class LinkPage(ctk.CTkScrollableFrame):
    def __init__(self, master, app, draft=None):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        cfg = app.cfg if draft is None else draft
        bar = ctk.CTkFrame(self, fg_color="transparent")
        bar.pack(fill="x", pady=(0, 10))
        title(bar, "Параметры связи").pack(side="left")
        accent_button(bar, "Сохранить параметры связи", self.save, width=250).pack(side="right")
        self.error_label = wrap(ctk.CTkLabel(self, text="", height=1, font=theme.FONT_BODY,
                                             text_color=theme.DANGER))
        if draft is not None:
            self.error_label.pack(fill="x", pady=(0, 9))

        self.key_card = key_card = card(self)
        key_card.pack(fill="x", pady=(6, 16))
        top = ctk.CTkFrame(key_card, fg_color="transparent")
        top.pack(fill="x", padx=theme.PAD, pady=(16, 7))
        h1(top, "Ключ привязки", "key").pack(side="left")
        ghost_button(top, "Обновить список", self.refresh_keys,
                     image=theme.icon("refresh", 16), width=170).pack(side="right")
        ghost_button(top, "Ключи", lambda: app._show("vault"), width=97).pack(side="right", padx=8)
        paragraph(key_card, "Для TX и RX выберите одну запись. Не используйте пароль хранилища "
                  "или других сервисов в качестве фразы привязки.", padx=theme.PAD)
        row, cs_row = columns(key_card, threshold=735, pady=(13, 17))
        muted(row, "Ключ пары").pack(anchor="w", pady=(0, 4))
        self.key_var = tk.StringVar(value=cfg.get("binding_label", ""))
        self.key_box = combo(row, variable=self.key_var, state="readonly", width=206,
                             placeholder="Выберите запись в «Ключах»", command=self._key_picked)
        self.key_preview = muted(row, "")
        self.key_preview.pack(side="right", padx=(8, 0))
        self.key_box.pack(side="left", fill="x", expand=True)
        muted(cs_row, "Позывной в Lua · до 16 символов: A–Z, a–z, 0–9, _ и -").pack(anchor="w", pady=(0, 4))
        self.callsign_var = tk.StringVar(value=cfg.get("callsign", ""))
        entry(cs_row, textvariable=self.callsign_var).pack(fill="x")

        at = card(self)
        at.pack(fill="x", pady=(0, 16))
        head = ctk.CTkFrame(at, fg_color="transparent")
        head.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 12))
        h1(head, "Управление частотами", "radio").pack(side="left")
        self.at_var = tk.BooleanVar(value=cfg.get("autotune_enabled", True))
        ctk.CTkSwitch(head, text="AUTO_TUNE", variable=self.at_var, font=theme.FONT_H2).pack(side="right")
        grid, help_box = columns(at, pady=(0, 16))
        grid.grid_columnconfigure(0, weight=1)
        self.at_ch = tk.IntVar(value=cfg.get("autotune_channel", 17))
        labeled_spin(grid, "Канал управления · CH6–12, 0 или 17–32",
                     self.at_ch, 0, 32).grid(row=0, column=0, columnspan=3, sticky="ew", pady=(0, 10))
        self.b1min = tk.IntVar(value=cfg.get("band1_min", GRID_MIN))
        self.b1max = tk.IntVar(value=cfg.get("band1_max", GRID_MAX))
        self.b2min = tk.IntVar(value=cfg.get("band2_min", 0))
        self.b2max = tk.IntVar(value=cfg.get("band2_max", 0))
        self.custom_min = tk.IntVar(value=cfg.get("custom_min", 0))
        self.custom_max = tk.IntVar(value=cfg.get("custom_max", 0))
        for col, label in enumerate(("Диапазон", "От, МГц", "До, МГц")):
            muted(grid, label).grid(row=1, column=col, sticky="w" if not col else "")
        for i, (label, start, end, minimum) in enumerate((
                ("Полоса 1", self.b1min, self.b1max, GRID_MIN),
                ("Полоса 2", self.b2min, self.b2max, 0),
                ("База · CUSTOM_FREQ", self.custom_min, self.custom_max, 0)), 2):
            ctk.CTkLabel(grid, text=label, font=theme.FONT_BODY).grid(row=i, column=0, sticky="w")
            number(grid, start, minimum, GRID_MAX).grid(row=i, column=1, padx=(10, 12), pady=4)
            number(grid, end, minimum, GRID_MAX).grid(row=i, column=2, pady=4)
        muted(grid, "Два нуля отключают вторую полосу или отдельную базу.").grid(
            row=5, column=0, columnspan=3, sticky="w", pady=(4, 0))
        paragraph(help_box, "0 — только база. Значения от 17 — постоянный автоподбор по потерям "
                  "и фоновому шуму. Для CH6–12: низ — база, середина — автоподбор, верх — весь заданный пул.")
        paragraph(help_box, "Центры ответов RX остаются в пределах CUSTOM_FREQ. При базе 0, 0 или с "
                  "CUSTOM_FREQ2 ответы следуют за управлением. Для смены карты нужны подтверждение TX "
                  "и телеметрия 1:2–1:16.", pady=(8, 0))
        paragraph(help_box, "SYNC сохраняется: 2403,125 МГц на широкой сетке, 2450,4 МГц на сетке "
                  "2400–2500 МГц и 2440,4 МГц на сетке EU CE.", pady=(8, 0))
        rule(at, theme.PAD)
        self.dual_var = tk.BooleanVar(value=cfg.get("dual_enabled", False))
        ctk.CTkSwitch(at, text="CUSTOM_FREQ2 · чередовать полосы вместо автоподбора",
                      variable=self.dual_var, font=theme.FONT_H2).pack(anchor="w", padx=theme.PAD, pady=(15, 6))
        paragraph(at, "SWITCH: задайте две непересекающиеся полосы и оставьте базу 0, 0. На CH6–12 нижнее "
                  "положение выбирает первую полосу, среднее — чередование, верхнее — вторую. "
                  "При 17 полосы чередуются постоянно. Это не Gemini. Изменение полос по Wi-Fi недоступно.",
                  padx=theme.PAD)
        paragraph(at, "По умолчанию и при выключенном AUTO_TUNE используется сетка 2100–2700 МГц. "
                  "Вне паспортной полосы работа не проверена. Используйте экранированный стенд, "
                  "соблюдайте местные ограничения и обновляйте обе платы вместе.",
                  color=theme.WARNING, padx=theme.PAD, pady=(10, theme.PAD))

        fast = card(self)
        fast.pack(fill="x", pady=(0, 16))
        h1(fast, "Приоритет каналов AUX · FAST_SWITCH", "wave").pack(
            anchor="w", padx=theme.PAD, pady=(theme.PAD, 7))
        paragraph(fast, "Выберите до четырёх каналов. В Hybrid изменения их положений передаются вне очереди. "
                  "В Wide приоритета нет. Стики и ARM передаются в каждом RC-пакете.", padx=theme.PAD)
        row = ctk.CTkFrame(fast, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD, pady=theme.PAD)
        self.fast_vars = []
        for bit in range(7):
            var = tk.BooleanVar(value=bool(cfg.get("fast_mask", 0) & (1 << bit)))
            self.fast_vars.append(var)
            ctk.CTkCheckBox(row, text=f"CH{bit + 6}", variable=var, width=84,
                            fg_color=theme.ACCENT).pack(side="left")

        self.snapshot = tk.BooleanVar(value=cfg.get("snapshot", False))
        rule(fast, theme.PAD)
        ctk.CTkSwitch(fast, text="SNAPSHOT · заменить Hybrid на обеих платах",
                      variable=self.snapshot, font=theme.FONT_H2).pack(anchor="w", padx=theme.PAD, pady=(15, 0))
        paragraph(fast, "Снимите флажки FAST_SWITCH. После записи пары при выключенном RX выберите "
                  "Switch Mode → Snapshot. CH6–8 (три положения) и CH9 (два) передаются вместе. "
                  "CH10–12 (три положения) обновляются по очереди. Режим не подходит для аналоговых AUX. "
                  "Проверьте все назначения без винтов.", padx=theme.PAD, pady=(7, theme.PAD))

        guard = card(self)
        guard.pack(fill="x", pady=(0, 16))
        h1(guard, "Защита линка", "link").pack(anchor="w", padx=theme.PAD, pady=(theme.PAD, 12))
        settings, guidance = columns(guard, pady=(0, 14))
        row = ctk.CTkFrame(settings, fg_color="transparent")
        row.pack(fill="x")
        self.bind_rate = option(row, values=[str(hz) for hz in BIND_RATES], width=140)
        saved_bind = cfg.get("binding_rate", 50)
        self.bind_rate.set(str(saved_bind) if type(saved_bind) is int and saved_bind in BIND_RATES else "—")
        self.bind_rate.pack(side="right")
        paragraph(row, "Скорость привязки TX и RX, Гц (Restore Pair)", color=theme.TEXT)
        paragraph(settings, "По умолчанию — 50 Гц. При изменении пересоберите обе платы. "
                  "Эта настройка не меняет рабочий Packet Rate.", pady=(7, 15))
        self.disc_var = tk.IntVar(value=cfg.get("disconnect_sec", 0))
        labeled_spin(settings, "Таймаут потери связи, с · DISCONNECT", self.disc_var, 0, 600).pack(fill="x")
        paragraph(settings, "0 сохраняет штатный таймаут. Подмены каналов нет. Настройте failsafe "
                  "полётного контроллера и проверьте его без винтов.", pady=(7, 0))
        paragraph(guidance, "После подключения RX откройте Packet Rate в Lua: 44 Гц (SF9), 24 Гц (SF10), "
                  "14 Гц (SF11), 7 Гц (SF12) или 3 Гц (SF12, 406,25 кГц). При ARM выбор заблокирован.")
        paragraph(guidance, "Wait session — дождитесь сеанса и повторите выбор. Rate: wait RX — ожидается "
                  "ответ приёмника, не контроллера. Rate unchanged — проверьте DISARM и телеметрию. "
                  "Check RC input — проверьте каналы пульта.", pady=(9, 0))
        paragraph(guard, "До ARM дождитесь синхронизации и проверьте каналы на контроллере. "
                  "На 14 Гц возможен RXLOSS при одной потере. На 7 Гц штатный ответ 1:16 занимает "
                  "отдельный слот и даёт паузу RC около 286 мс. На 3 Гц слот длится 333 мс, а при "
                  "штатном 1:16 пауза достигает 667 мс даже без потерь. Сравните режимы на вкладке «Стенд».",
                  color=theme.WARNING, padx=theme.PAD, pady=(0, theme.PAD))

        relay = card(self)
        relay.pack(fill="x", pady=(0, theme.PAD))
        head = ctk.CTkFrame(relay, fg_color="transparent")
        head.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        h1(head, "Светодиод приёмника", "rx").pack(side="left")
        self.relay_var = tk.BooleanVar(value=cfg.get("relay_enabled", False))
        ctk.CTkSwitch(head, text="RELAY", variable=self.relay_var, font=theme.FONT_H2).pack(side="right")
        rgrid, notes = columns(relay, pady=(10, theme.PAD))
        paragraph(notes, "Выход LED на Nano (GPIO16) активен в выбранном положении при свежих данных "
                  "управления. Инверсия меняет полярность выхода. В режиме RELAY штатная индикация связи отключена.")
        paragraph(notes, "Код — число положений × 10 + номер активного положения. "
                  "Например, 31 — первое из трёх, 11 — любое.", pady=(8, 0))
        self.relay_ch = tk.IntVar(value=cfg.get("relay_led_channel", 8))
        self.relay_pos = tk.IntVar(value=cfg.get("relay_led_pos", 31))
        labeled_spin(rgrid, "Канал управления · CH6–12", self.relay_ch, 6, 12).pack(fill="x", pady=3)
        labeled_spin(rgrid, "Код положения", self.relay_pos, 11, 99).pack(fill="x", pady=3)
        self.relay_inv = tk.BooleanVar(value=cfg.get("relay_led_mode", 0) == 1)
        ctk.CTkCheckBox(rgrid, text="Инверсия", variable=self.relay_inv,
                        font=theme.FONT_BODY).pack(anchor="w", pady=(9, 0))

        tp = card(self)
        tp.pack(fill="x", pady=(0, theme.PAD))
        head = ctk.CTkFrame(tp, fg_color="transparent")
        head.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        h1(head, "Мощность передатчика", "module").pack(side="left")
        self.tp_var = tk.BooleanVar(value=cfg.get("txpower_enabled", False))
        ctk.CTkSwitch(head, text="TX_POWER", variable=self.tp_var, font=theme.FONT_H2).pack(side="right")
        tgrid, power = columns(tp, pady=(10, theme.PAD))
        self.tp_ch = tk.IntVar(value=cfg.get("txpower_channel", 12))
        labeled_spin(tgrid, "Канал управления · CH6–16", self.tp_ch, 6, 16).pack(fill="x")
        paragraph(tgrid, "Задайте мощность в мВт для 2–6 положений переключателя. В остальных полях оставьте "
                  "нули. Положительное число — ближайший фиксированный уровень. Отрицательное — динамический "
                  "режим с пределом по модулю числа, с округлением вниз. Действуют ограничения платы.", pady=(12, 0))
        self.tp_vals = []
        power.grid_columnconfigure((0, 1, 2), weight=1, uniform="power")
        for i in range(6):
            var = tk.IntVar(value=cfg.get("txpower_p%d" % (i + 1), 0))
            self.tp_vals.append(var)
            r, c = divmod(i, 3)
            muted(power, f"Положение {i + 1}").grid(row=2 * r, column=c, pady=(3, 4))
            number(power, var, -TX_POWER_LIMIT, TX_POWER_LIMIT, step=50).grid(row=2 * r + 1, column=c)

        accent_button(self, "Сохранить параметры связи", self.save, width=250).pack(anchor="e", pady=(0, 6))
        self.refresh_keys()

    def refresh_keys(self):
        labels = self.app.vault_key_labels()
        if labels:
            self.key_box.configure(values=labels, state="readonly")
            if self.key_var.get() not in labels:
                saved = self.app.cfg.get("binding_label")
                self.key_var.set(saved if saved in labels else labels[0])
            self._key_picked(self.key_var.get())
        else:
            self.key_box.configure(values=[], state="disabled")
            self.key_var.set("")
            self.key_preview.configure(text="")

    def _key_picked(self, label):
        phrase = self.app.vault_phrase(label)
        self.key_preview.configure(
            text=MASK if phrase else "ключ не найден")

    def collect(self):
        cfg = {
            "binding_label": self.key_var.get(),
            "binding_phrase": self.app.vault_phrase(self.key_var.get()) or "",
            "callsign": self.callsign_var.get(),
            "autotune_enabled": self.at_var.get(),
            "dual_enabled": self.dual_var.get(),
            "snapshot": self.snapshot.get(),
            "fast_mask": sum(1 << i for i, var in enumerate(self.fast_vars) if var.get()),
            "autotune_channel": self.at_ch.get(),
            "band1_min": self.b1min.get(),
            "band1_max": self.b1max.get(),
            "band2_min": self.b2min.get(),
            "band2_max": self.b2max.get(),
            "custom_min": self.custom_min.get(),
            "custom_max": self.custom_max.get(),
            "lock_rate_armed": True,
            "binding_rate": int(self.bind_rate.get()) if self.bind_rate.get() != "—" else None,
            "disconnect_sec": self.disc_var.get(),
            "relay_enabled": self.relay_var.get(),
            "relay_led_channel": self.relay_ch.get(),
            "relay_led_pos": self.relay_pos.get(),
            "relay_led_mode": 1 if self.relay_inv.get() else 0,
            "txpower_enabled": self.tp_var.get(),
            "txpower_channel": self.tp_ch.get(),
        }
        for i, var in enumerate(self.tp_vals):
            cfg["txpower_p%d" % (i + 1)] = var.get()
        return cfg

    def save(self):
        if not self.error_label.winfo_manager():
            self.error_label.pack(fill="x", before=self.key_card, pady=(0, 9))
        self.error_label.configure(text="", text_color=theme.DANGER)
        self._parent_canvas.yview_moveto(0)
        try:
            values = self.collect()
        except tk.TclError:
            self.error_label.configure(text="Проверьте числовые поля.")
            return
        if self.app.save_link_config(values, self.error_label):
            self.error_label.configure(text="Параметры связи сохранены. Для применения соберите обе платы заново.",
                                       text_color=theme.SUCCESS)


class VaultPage(ctk.CTkFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        self._body = None
        self._reveal_timers = {}
        self.refresh()

    def refresh(self):
        for timer in self._reveal_timers.values():
            self.after_cancel(timer)
        self._reveal_timers.clear()
        if self._body is not None:
            self._body.destroy()
        self._body = ctk.CTkFrame(self, fg_color="transparent")
        self._body.pack(fill="both", expand=True)
        if self.app.vault.is_open:
            self._open_view()
        else:
            self._locked_view()

    def _locked_view(self):
        box = card(self._body)
        box.place(relx=.5, rely=.48, anchor="center")
        exists = self.app.vault.exists()
        ctk.CTkLabel(box, text="", image=theme.icon("lock", 78)).pack(pady=(28, 12))
        title(box, "Хранилище ключей" if exists else "Создание хранилища").pack(
            padx=34, pady=(0, 10))
        prompt = ("Введите пароль для доступа к сохранённым ключам." if exists else
                  "Придумайте пароль из 12 или более символов.\nОн защищает ключи и не привязан к этому ПК.")
        ctk.CTkLabel(box, text=prompt, font=theme.FONT_BODY, text_color=theme.TEXT_MUTED,
                     wraplength=435, justify="center").pack(padx=35)
        self._pass = entry(box, show="•", placeholder_text="Пароль хранилища", width=420, height=45)
        self._pass.pack(padx=35, pady=(21, 4), fill="x")
        self._pass.bind("<Return>", lambda _e: self._unlock())
        self._msg = ctk.CTkLabel(box, text="", text_color=theme.DANGER,
                                 font=theme.FONT_SMALL, height=20, wraplength=420)
        self._msg.pack(padx=35)
        accent_button(box, "Открыть хранилище" if exists else "Создать хранилище",
                      self._unlock, height=45).pack(padx=35, pady=(0, 14), fill="x")
        muted(box, "Автоблокировка через 5 минут бездействия").pack(pady=(0, 23))

    def _unlock(self):
        try:
            if self.app.vault.exists():
                self.app.vault.open(self._pass.get())
            else:
                if not self._confirm(self._pass.get()):
                    return
                self.app.vault.create(self._pass.get())
        except Exception as exc:
            self._msg.configure(text=str(exc))
            return
        finally:
            self._pass.delete(0, "end")
        self.app.on_vault_opened()
        self.refresh()

    def _confirm(self, password):
        repeat = simpledialog.askstring("Зарница", "Повторите новый пароль:",
                                        show="•", parent=self)
        if repeat is None:
            return False
        if password != repeat:
            raise ValueError("Пароли не совпадают")
        return True

    def _change_password(self):
        if self._busy():
            return
        password = simpledialog.askstring("Зарница", "После смены пароля соберите .znfw заново.\n"
                                          "Новый пароль (от 12 символов):",
                                          show="•", parent=self)
        if password is None or not self.app.vault.is_open:
            return
        try:
            if self._confirm(password):
                self.app.vault.change_passphrase(password)
                self.refresh()
        except Exception as exc:
            self.app.log("Хранилище: %s" % exc)

    def _open_view(self):
        top = ctk.CTkFrame(self._body, fg_color="transparent")
        top.pack(fill="x", pady=(0, theme.PAD))
        title(top, "Ключи привязки").pack(side="left")
        ghost_button(top, "Закрыть хранилище", self._lock, image=theme.icon("lock", 18),
                     width=205).pack(side="right")
        ghost_button(top, "Сменить пароль", self._change_password, width=160).pack(side="right", padx=8)
        if self.app.vault.legacy:
            muted(self._body, "Старый формат. Смена пароля обновит его до scrypt + AES-256-GCM. "
                  "Старые версии приложения не откроют новый файл.",
                  wraplength=640, justify="left").pack(anchor="w", pady=(0, 10))

        add = card(self._body)
        add.pack(fill="x", pady=(0, theme.PAD))
        h1(add, "Новый ключ пары TX + RX", "key").pack(anchor="w", padx=theme.PAD, pady=(theme.PAD, 6))
        paragraph(add, "Пустые поля заполнятся автоматически. Название пары не зашифровано. "
                  "Фраза хранится в файле vault.dat.", padx=theme.PAD, pady=(0, 14))
        row = ctk.CTkFrame(add, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD)
        self._generate_button = accent_button(row, "Сгенерировать ключ", self._generate, width=200)
        self._generate_button.pack(side="right")
        self._label = entry(row, placeholder_text="Название пары", width=160)
        self._label.pack(side="left", expand=True, fill="x")
        self._phrase = entry(row, placeholder_text="Своя фраза привязки", show="•", width=150)
        self._phrase.pack(side="left", padx=8, expand=True, fill="x")
        self._key_status = wrap(muted(add, "", wraplength=720))
        self._key_status.pack(fill="x", padx=theme.PAD, pady=(6, 8))

        h2(self._body, "Сохранённые ключи").pack(anchor="w", pady=(0, 6))
        self._list = ctk.CTkScrollableFrame(self._body, fg_color=theme.BG_APP, corner_radius=0)
        self._list.pack(fill="both", expand=True)
        self._reload_list()

    def _reload_list(self):
        for child in self._list.winfo_children():
            child.destroy()
        keys = self.app.vault.keys()
        if not keys:
            muted(self._list, "Пока нет ключей. Создайте первую запись для пары.").pack(anchor="w", pady=12)
        for i, key in enumerate(keys):
            row = card(self._list)
            row.pack(fill="x", pady=4)
            row.grid_columnconfigure((0, 1), weight=1, uniform="key")
            info = ctk.CTkFrame(row, fg_color="transparent")
            info.grid(row=0, column=0, sticky="ew", padx=theme.PAD, pady=12)
            wrap(h2(info, key["label"])).pack(fill="x")
            muted(info, time.strftime("%d.%m.%Y", time.localtime(key["created"]))).pack(anchor="w")
            preview = wrap(muted(row, MASK))
            preview.grid(row=0, column=1, sticky="ew", padx=10, pady=12)
            ghost_button(row, "Удалить", lambda n=i: self._delete(n),
                         width=100, text_color=theme.DANGER).grid(row=0, column=3, padx=(8, theme.PAD))
            btn = ghost_button(row, "Показать", None, width=114)
            btn.grid(row=0, column=2)
            btn.configure(command=lambda b=btn, p=preview, n=i: self._reveal(b, p, n))

    def _reveal(self, btn, label, index):
        label.configure(text=self.app.vault.keys()[index]["phrase"])
        self._reveal_timers[index] = self.after(10000, lambda: self._hide(btn, label, index))
        btn.configure(text="Скрыть", command=lambda: self._hide(btn, label, index))

    def _hide(self, btn, label, index):
        self.after_cancel(self._reveal_timers.pop(index))
        label.configure(text=MASK)
        btn.configure(text="Показать",
                      command=lambda: self._reveal(btn, label, index))

    def _busy(self):
        if not self.app.operation_pending:
            return False
        self._key_status.configure(text="Дождитесь завершения текущей операции.", text_color=theme.WARNING)
        return True

    def _generate(self):
        if self._busy():
            return
        try:
            label = self._label.get().strip() or "Пара " + secrets.token_hex(3).upper()
            phrase = self._phrase.get().strip() or secrets.token_urlsafe(16)
            self.app.vault.add_key(label, phrase)
        except VaultError as exc:
            self._key_status.configure(text=str(exc), text_color=theme.DANGER)
            return
        except OSError:
            self._key_status.configure(text="Не удалось записать vault.dat.", text_color=theme.DANGER)
            return
        self.app.on_vault_opened(select_label=label)
        self.refresh()
        self._key_status.configure(text=f"Ключ «{label}» сохранён и выбран. Сохраните параметры на вкладке «Связь» "
                                   "и сделайте резервную копию vault.dat.", text_color=theme.SUCCESS)

    def _delete(self, index):
        if self._busy():
            return
        revision = self.app.vault.revision
        if not messagebox.askyesno("Удалить ключ пары?",
                                   "Для доступа к прежним сборкам потребуется резервная копия vault.dat. "
                                   "Удалить запись?", parent=self, default=messagebox.NO):
            return
        if revision is not self.app.vault.revision:  # Auto-lock while dialog was open.
            return
        try:
            self.app.vault.delete_key(index)
        except OSError:
            self._key_status.configure(text="Не удалось записать vault.dat.", text_color=theme.DANGER)
            return
        self.app.on_vault_opened()
        self.refresh()

    def _lock(self):
        self.app.lock_vault()


class ProfileBands(tk.Canvas):
    """Preview the template's configured intervals, not hardware measurements."""

    def __init__(self, parent, values):
        super().__init__(parent, width=1, height=round(parent._apply_widget_scaling(50)),
                         bg=theme.BG_CARD, highlightthickness=0)
        self.bands = [(values.get("band1_min", GRID_MIN), values.get("band1_max", GRID_MAX))]
        if values.get("band2_max"):
            self.bands.append((values["band2_min"], values["band2_max"]))
        self.color = theme.ACCENT if values["autotune_enabled"] else theme.SUBTLE
        self.bind("<Configure>", self._draw)

    def _draw(self, event):
        self.delete("all")
        low, high = self.bands[0][0], self.bands[-1][1]
        s = self.master._get_widget_scaling()
        width = event.width - 8 * s
        self.create_line(4 * s, 13 * s, event.width - 4 * s, 13 * s,
                         width=8 * s, fill=theme.BG_INPUT, capstyle="round")
        for a, b in self.bands:
            x, y = (4 * s + width * (value - low) / (high - low) for value in (a, b))
            self.create_line(x, 12 * s, y, 12 * s, width=6 * s, fill=self.color, capstyle="round")
            for value, pos in ((a, x), (b, y)):
                self.create_text(pos, 34 * s, text=str(value), fill=theme.TEXT_MUTED,
                                 font=self.master._apply_font_scaling(theme.FONT_MONO),
                                 anchor="w" if value == low else "e" if value == high else "center")


class ProfilesPage(ctk.CTkScrollableFrame):
    PROFILES = [
        ("Без автоподбора", "AUTO_TUNE выключен. Доступна вся сетка 2100–2700 МГц. Таймаут потери связи — штатный.",
         {"autotune_enabled": False, "dual_enabled": False, "lock_rate_armed": True,
          "disconnect_sec": 0, "relay_enabled": False}),
        ("Весь диапазон", "Постоянный автоподбор на сетке 2100–2700 МГц. Телеметрия Std: 1:16 на всех скоростях.",
         {"autotune_enabled": True, "dual_enabled": False, "autotune_channel": 17,
          "band1_min": GRID_MIN, "band1_max": GRID_MAX, "band2_min": 0, "band2_max": 0,
          "custom_min": 0, "custom_max": 0,
          "lock_rate_armed": True, "disconnect_sec": 0, "relay_enabled": False}),
        ("Два участка", "Среднее положение CH7 включает автоподбор на участках 2100–2350 и 2450–2700 МГц. "
                         "Частота SYNC — 2403,125 МГц.",
         {"autotune_enabled": True, "dual_enabled": False, "autotune_channel": 7,
          "band1_min": GRID_MIN, "band1_max": 2350, "band2_min": 2450, "band2_max": GRID_MAX,
          "custom_min": 0, "custom_max": 0,
          "lock_rate_armed": True, "disconnect_sec": 0, "relay_enabled": False}),
        ("SWITCH по CH7", "Полосы 2400–2430 и 2455–2480 МГц с общей частотой SYNC. "
                          "В среднем положении CH7 они чередуются.",
         {"autotune_enabled": True, "dual_enabled": True, "autotune_channel": 7,
          "band1_min": 2400, "band1_max": 2430, "band2_min": 2455, "band2_max": 2480,
          "custom_min": 0, "custom_max": 0, "lock_rate_armed": True}),
    ]

    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        title(self, "Профили связи").pack(anchor="w", pady=(0, 7))
        paragraph(self, "Шаблон откроется на вкладке «Связь». Проверьте настройки и сохраните их вручную.",
                  pady=(0, 17))
        grid = ctk.CTkFrame(self, fg_color="transparent")
        grid.pack(fill="x")
        grid.grid_columnconfigure((0, 1), weight=1, uniform="profile")
        for index, (name, desc, values) in enumerate(self.PROFILES):
            frame = card(grid)
            r, c = divmod(index, 2)
            frame.grid(row=r, column=c, sticky="nsew", padx=(8 * c, 8 * (1 - c)), pady=(0, 16))
            bar = ctk.CTkFrame(frame, fg_color="transparent")
            bar.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 10))
            symbol = ("settings", "radio", "profile", "swap")[index]
            ctk.CTkLabel(bar, text="", image=theme.icon(symbol, 41), width=52, height=52,
                         fg_color=theme.BG_INPUT, corner_radius=12).pack(side="left", padx=(0, 12))
            h1(bar, name).pack(side="left")
            paragraph(frame, desc, padx=theme.PAD, pady=(0, 12))
            bottom = ctk.CTkFrame(frame, fg_color="transparent")
            bottom.pack(side="bottom", fill="x", padx=theme.PAD, pady=(7, 17))
            muted(bottom, "Границы полос, МГц").pack(side="left")
            ghost_button(bottom, "Применить", lambda v=values: self._apply(v),
                         width=124, text_color=theme.ACCENT_HOVER, font=theme.FONT_H2).pack(side="right")
            ProfileBands(frame, values).pack(side="bottom", fill="x", padx=theme.PAD)
        paragraph(self, "Программные границы не гарантируют работу оборудования. За пределами штатной полосы "
                  "используйте экранированный стенд и соблюдайте местные ограничения.", color=theme.WARNING)

    def _apply(self, values):
        self.app.apply_profile(values)


class ConsolePage(ctk.CTkFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        top = ctk.CTkFrame(self, fg_color="transparent")
        top.pack(fill="x", pady=(0, 16))
        title(top, "Консоль").pack(side="left")
        ghost_button(top, "Очистить", self.clear, width=120).pack(side="right")
        panel = card(self)
        panel.pack(fill="both", expand=True)
        h1(panel, "Журнал операций", "terminal").pack(anchor="w", padx=theme.PAD, pady=(17, 12))
        self.text = LogBox(panel, fg_color=theme.BG_INPUT, border_width=1,
                           border_color=theme.BORDER, border_spacing=14, spacing3=4,
                           text_color=theme.TEXT, font=theme.FONT_MONO,
                           corner_radius=11, wrap="word")
        self.text.pack(fill="both", expand=True, padx=16, pady=(0, 16))
        self.text.tag_config("error", foreground=theme.DANGER)
        self.text.tag_config("step", foreground=theme.ACCENT_HOVER)
        self.text.tag_config("ok", foreground=theme.SUCCESS)
        self.text.configure(state="disabled")

    def append(self, line):
        tag = {"!!": "error", "→ ": "step", "==": "ok"}.get(line[:2])
        self.text.configure(state="normal")
        self.text.insert("end", line + "\n", tag)
        self.text.see("end")
        self.text.configure(state="disabled")

    def clear(self):
        self.text.configure(state="normal")
        self.text.delete("1.0", "end")
        self.text.configure(state="disabled")
