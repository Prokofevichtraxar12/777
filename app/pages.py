"""Страницы приложения «Зарница»: прошивка, параметры связи, ключи, профили, консоль."""

import secrets
import time
import tkinter as tk
from tkinter import messagebox, simpledialog

import customtkinter as ctk

import theme
from config_gen import BIND_RATES, GRID_MIN, GRID_MAX
from devices import DEVICES, DEVICE_ORDER
from backend import list_ports
from vault import VaultError


def card(parent):
    return ctk.CTkFrame(parent, fg_color=theme.BG_CARD, corner_radius=theme.CORNER,
                        border_width=1, border_color=theme.BORDER)


def h1(parent, text):
    return ctk.CTkLabel(parent, text=text, font=theme.FONT_H1, text_color=theme.TEXT)


def h2(parent, text):
    return ctk.CTkLabel(parent, text=text, font=theme.FONT_H2, text_color=theme.TEXT)


def muted(parent, text, **kw):
    return ctk.CTkLabel(parent, text=text, font=theme.FONT_SMALL,
                        text_color=theme.TEXT_MUTED, **kw)


def accent_button(parent, text, command, **kw):
    kw.setdefault("height", 40)
    return ctk.CTkButton(parent, text=text, command=command,
                         fg_color=theme.ACCENT, hover_color=theme.ACCENT_HOVER,
                         text_color="white", font=theme.FONT_H2,
                         corner_radius=8, **kw)


def ghost_button(parent, text, command, **kw):
    kw.setdefault("height", 38)
    return ctk.CTkButton(parent, text=text, command=command,
                         fg_color=theme.BG_CARD, hover_color=theme.BG_CARD_HOVER,
                         border_color=theme.BORDER, border_width=1,
                         text_color=theme.TEXT, font=theme.FONT_BODY,
                         corner_radius=8, **kw)


def entry(parent, **kw):
    return ctk.CTkEntry(parent, fg_color=theme.BG_INPUT, border_color=theme.BORDER,
                        border_width=1, height=38, text_color=theme.TEXT,
                        font=theme.FONT_BODY, **kw)


def combo(parent, **kw):
    return ctk.CTkComboBox(parent, fg_color=theme.BG_CARD, border_color=theme.BORDER,
                           border_width=1, height=38, text_color=theme.TEXT,
                           font=theme.FONT_BODY, button_color=theme.BG_APP,
                           button_hover_color=theme.ACCENT_DIM, **kw)


def title(parent, text):
    return ctk.CTkLabel(parent, text=text, font=theme.FONT_TITLE, text_color=theme.TEXT)


def number(parent, var, low, high, width=8, step=1):
    return tk.Spinbox(parent, from_=low, to=high, textvariable=var, width=width,
                      increment=step, justify="center",
                      bg=theme.BG_INPUT, fg=theme.TEXT, buttonbackground=theme.BG_CARD,
                      insertbackground=theme.TEXT, relief="solid", bd=0, highlightthickness=1,
                      highlightbackground=theme.BORDER, highlightcolor=theme.ACCENT,
                      font=(theme.FONT_FAMILY, -14))


def labeled_spin(parent, label, var, from_, to):
    row = ctk.CTkFrame(parent, fg_color="transparent")
    ctk.CTkLabel(row, text=label, font=theme.FONT_BODY, width=526, anchor="w",
                 text_color=theme.TEXT_MUTED).pack(side="left", padx=(0, 12))
    number(row, var, from_, to).pack(side="right", ipady=4)
    return row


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

        top = ctk.CTkFrame(self, fg_color="transparent")
        top.pack(fill="x", pady=(0, theme.PAD))
        ghost_button(top, "←  В каталог", back).pack(side="right")
        title(top, "Проверка перед прошивкой").pack(side="left")
        pair = card(self)
        pair.pack(fill="x", pady=(0, theme.PAD))
        h1(pair, "Зарница 1 — прошивка пары TX + RX").pack(anchor="w", padx=theme.PAD,
                                               pady=(theme.PAD, 4))
        muted(pair, "Снимите винты. На TX12 обновляется только внутренний радиомодуль. "
                    "Профиль Micro TX — только для версии 2,4 ГГц 1 Вт. "
                    "У двух Nano разные настройки питания и мощности. "
                    "Выберите ключ и сохраните «Связь». Для прошивки .znfw нужны то же "
                    "хранилище и та же пара. Предпочтителен UART: по WiFi образ "
                    "передаётся открытым HTTP. На плате шифрование не включается.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        accent_button(pair, "Собрать и прошить пару", self.flash_pair).pack(
            anchor="w", padx=theme.PAD, pady=theme.PAD)

        for preset in DEVICE_ORDER:
            self._device_card(preset)

    def show_pair(self, pair):
        for frame in self.cards.values():
            frame.pack_forget()
        for key in pair:
            self._sync_method(key)
            self.cards[key].pack(fill="x", pady=(0, theme.PAD))

    def _device_card(self, preset):
        dev = DEVICES[preset]
        frame = card(self)
        self.cards[preset] = frame

        top = ctk.CTkFrame(frame, fg_color="transparent")
        top.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        h1(top, dev["name"]).pack(side="left")
        badge = ctk.CTkLabel(top, text=" " + dev["role"] + " ", font=theme.FONT_SMALL,
                             fg_color=theme.ACCENT_DIM, text_color=theme.TEXT,
                             corner_radius=6)
        badge.pack(side="left", padx=10)
        muted(top, dev["chip"]).pack(side="right")

        row = ctk.CTkFrame(frame, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD, pady=4)

        self.method_vars[preset] = tk.StringVar(value="UART")
        seg = ctk.CTkSegmentedButton(row, values=["UART", "WiFi"],
                                     variable=self.method_vars[preset],
                                     fg_color=theme.BG_INPUT,
                                     selected_color=theme.ACCENT,
                                     selected_hover_color=theme.ACCENT_HOVER,
                                     unselected_color=theme.TEXT_MUTED,
                                     text_color="white",
                                     command=lambda _v, p=preset: self._sync_method(p))
        seg.pack(side="left")

        self.port_vars[preset] = tk.StringVar(value="")
        port_box = combo(row, values=list_ports(), variable=self.port_vars[preset],
                         width=138)
        port_box.pack(side="left", padx=8)
        self.port_boxes[preset] = port_box
        ghost_button(row, "Обновить", lambda p=preset: self.refresh_ports(p),
                     width=90).pack(side="left")

        self.addr_vars[preset] = tk.StringVar(value="10.0.0.1")
        addr_entry = entry(row, textvariable=self.addr_vars[preset], width=115)
        muted(row, "IP:").pack(side="left", padx=(16, 4))
        addr_entry.pack(side="left")
        self.addr_entries[preset] = addr_entry

        self.erase_vars[preset] = tk.BooleanVar(value=False)
        ctk.CTkCheckBox(row, text="Полное стирание", variable=self.erase_vars[preset],
                        fg_color=theme.ACCENT, hover_color=theme.ACCENT_HOVER,
                        text_color=theme.TEXT_MUTED,
                        font=theme.FONT_SMALL).pack(side="right")

        btns = ctk.CTkFrame(frame, fg_color="transparent")
        btns.pack(fill="x", padx=theme.PAD, pady=(4, theme.PAD))
        ghost_button(btns, "Собрать", lambda p=preset: self.app.build(p),
                     width=120).pack(side="left")
        accent_button(btns, "Прошить", lambda p=preset: self.app.flash(p, self),
                      width=120).pack(side="left", padx=8)
        ghost_button(btns, "Собрать и прошить",
                     lambda p=preset: self.app.build_and_flash(p, self),
                     width=170).pack(side="left")
        muted(frame, dev["wifi_hint"]).pack(anchor="w", padx=theme.PAD, pady=(0, 12))
        self._sync_method(preset)

    def _sync_method(self, preset):
        wifi = self.method_vars[preset].get() == "WiFi"
        state = "normal" if wifi else "disabled"
        self.addr_entries[preset].configure(state=state)

    def refresh_ports(self, preset):
        ports = list_ports()
        self.port_boxes[preset].configure(values=ports)
        if self.port_vars[preset].get() not in ports:
            self.port_vars[preset].set(ports[0] if len(ports) == 1 else "")
        return ports

    def selected_port(self, preset):
        return self.port_vars[preset].get().strip()

    def use_wifi(self, preset):
        return self.method_vars[preset].get() == "WiFi"

    def address(self, preset):
        return self.addr_vars[preset].get().strip() or "10.0.0.1"

    def erase(self, preset):
        return self.erase_vars[preset].get()

    def flash_pair(self):
        self.app.flash_pair(self)


class LinkPage(ctk.CTkScrollableFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        cfg = app.cfg
        title(self, "Параметры связи").pack(anchor="w", pady=(0, theme.PAD))

        key_card = card(self)
        key_card.pack(fill="x", pady=(0, theme.PAD))
        h1(key_card, "Ключ привязки").pack(anchor="w", padx=theme.PAD,
                                           pady=(theme.PAD, 4))
        muted(key_card, "Для TX и RX выберите одну запись. Фраза задаёт идентификатор пары. "
                        "Не используйте пароль от хранилища или других сервисов.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        row = ctk.CTkFrame(key_card, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        self.key_var = tk.StringVar(value=cfg.get("binding_label", ""))
        self.key_box = combo(row, variable=self.key_var, width=260,
                             values=["— откройте хранилище —"], command=self._key_picked)
        self.key_box.pack(side="left")
        self.key_preview = muted(row, "")
        self.key_preview.pack(side="left", padx=12)
        ghost_button(row, "Обновить список", self.refresh_keys,
                     width=140).pack(side="right")

        ghost_button(row, "Ключи", lambda: app._show("vault"), width=95).pack(
            side="right", padx=8)
        cs_row = ctk.CTkFrame(key_card, fg_color="transparent")
        cs_row.pack(fill="x", padx=theme.PAD, pady=(0, theme.PAD))
        muted(cs_row, "Позывной владельца (водяной знак, до 16 латинских символов):"
              ).pack(side="left")
        self.callsign_var = tk.StringVar(value=cfg.get("callsign", ""))
        entry(cs_row, textvariable=self.callsign_var, width=180).pack(side="right")

        at = card(self)
        at.pack(fill="x", pady=(0, theme.PAD))
        head = ctk.CTkFrame(at, fg_color="transparent")
        head.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        h1(head, "Управление частотами — AUTO_TUNE / SWITCH").pack(side="left")
        self.at_var = tk.BooleanVar(value=cfg.get("autotune_enabled", True))
        ctk.CTkSwitch(head, text="", variable=self.at_var,
                      progress_color=theme.ACCENT).pack(side="right")
        muted(at, "17 — постоянный автоподбор по потерям и фоновому шуму. Для CH6–12: "
                  "низ — CUSTOM_FREQ (0,0 — вся сетка), середина — RX меняет набор "
                  "частот по качеству приёма, верх — обе заданные полосы целиком. "
                  "SYNC всегда используется: 2403,125 МГц на широкой сетке или 2450,4 МГц, "
                  "если все заданные интервалы внутри 2400–2500 МГц. Для смены карты "
                  "нужны подтверждение TX и телеметрия 1:2–1:16. Обновите обе платы вместе.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        muted(at, "По умолчанию и при отключении AUTO_TUNE — 2100–2700 МГц. "
                  "За пределами паспортной полосы работа не проверена. Используйте "
                  "экранированный стенд и соблюдайте местные ограничения на передачу.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD, pady=(6, 0))
        grid = ctk.CTkFrame(at, fg_color="transparent")
        grid.pack(fill="x", padx=theme.PAD, pady=theme.PAD)
        self.at_ch = tk.IntVar(value=cfg.get("autotune_channel", 17))
        labeled_spin(grid, "Канал CH6–12 (0 = база, 17+ = без переключателя)",
                     self.at_ch, 0, 32).grid(row=0, column=0, sticky="ew", pady=3)
        self.b1min = tk.IntVar(value=cfg.get("band1_min", GRID_MIN))
        self.b1max = tk.IntVar(value=cfg.get("band1_max", GRID_MAX))
        self.b2min = tk.IntVar(value=cfg.get("band2_min", 0))
        self.b2max = tk.IntVar(value=cfg.get("band2_max", 0))
        labeled_spin(grid, "Поддиапазон 1, min (МГц)", self.b1min, GRID_MIN, GRID_MAX
                     ).grid(row=1, column=0, sticky="ew", pady=3)
        labeled_spin(grid, "Поддиапазон 1, max (МГц)", self.b1max, GRID_MIN, GRID_MAX
                     ).grid(row=2, column=0, sticky="ew", pady=3)
        labeled_spin(grid, "Поддиапазон 2, min (0 = выкл)", self.b2min, 0, GRID_MAX
                     ).grid(row=3, column=0, sticky="ew", pady=3)
        labeled_spin(grid, "Поддиапазон 2, max", self.b2max, 0, GRID_MAX
                     ).grid(row=4, column=0, sticky="ew", pady=3)
        self.custom_min = tk.IntVar(value=cfg.get("custom_min", 0))
        self.custom_max = tk.IntVar(value=cfg.get("custom_max", 0))
        labeled_spin(grid, "CUSTOM_FREQ, min (МГц)", self.custom_min, 0, GRID_MAX
                     ).grid(row=5, column=0, sticky="ew", pady=3)
        labeled_spin(grid, "CUSTOM_FREQ, max (МГц)", self.custom_max, 0, GRID_MAX
                     ).grid(row=6, column=0, sticky="ew", pady=3)
        self.dual_var = tk.BooleanVar(value=cfg.get("dual_enabled", False))
        ctk.CTkSwitch(at, text="CUSTOM_FREQ2 — чередовать полосы вместо AUTO_TUNE",
                      variable=self.dual_var, progress_color=theme.ACCENT).pack(anchor="w", padx=theme.PAD)
        muted(at, "Задайте два непересекающихся поддиапазона выше. Первый станет CUSTOM_FREQ, "
                  "второй — CUSTOM_FREQ2. Отдельная база — 0,0. CH6–12: низ — первая полоса, "
                  "середина — чередование, верх — вторая. 17 — всегда чередовать. "
                  "SYNC сохраняется. Не Gemini. Изменение полос через Wi-Fi в этом режиме отключено.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD, pady=(6, theme.PAD))

        fast = card(self)
        fast.pack(fill="x", pady=(0, theme.PAD))
        h1(fast, "FAST_SWITCH — приоритет AUX в Hybrid").pack(anchor="w", padx=theme.PAD, pady=(theme.PAD, 4))
        muted(fast, "До четырёх каналов. При изменении положения они передаются раньше очереди. "
                    "В Wide приоритета нет. Стики и ARM передаются в каждом RC-пакете.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        row = ctk.CTkFrame(fast, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD, pady=theme.PAD)
        self.fast_vars = []
        for bit in range(7):
            var = tk.BooleanVar(value=bool(cfg.get("fast_mask", 0) & (1 << bit)))
            self.fast_vars.append(var)
            ctk.CTkCheckBox(row, text=f"CH{bit + 6}", variable=var, width=84,
                            fg_color=theme.ACCENT).pack(side="left")

        guard = card(self)
        guard.pack(fill="x", pady=(0, theme.PAD))
        h1(guard, "Защита линка").pack(anchor="w", padx=theme.PAD, pady=(theme.PAD, 4))
        muted(guard, "После подключения RX в меню Lua: Packet Rate → 44 Гц (SF9), 24 Гц (SF10), 14 Гц (SF11) "
                     "или 7 Гц (SF12). При ARM выбор заблокирован. Rate: wait RX — ожидание подтверждения "
                     "приёмника, не контроллера. Rate unchanged — скорость не изменилась, проверьте DISARM "
                     "и телеметрию. Check RC input — проверьте каналы пульта. До ARM дождитесь повторной "
                     "синхронизации и проверьте каналы на контроллере. На 7 Гц при 1:4 телеметрия и SYNC "
                     "подряд дают паузу около 429 мс. Проверьте failsafe без винтов.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD, pady=4)
        row = ctk.CTkFrame(guard, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD, pady=6)
        muted(row, "Скорость привязки TX и RX, Гц (только Bind)").pack(side="left")
        self.bind_rate = ctk.CTkOptionMenu(row, values=[str(hz) for hz in BIND_RATES],
                                           width=100, fg_color=theme.BG_INPUT, text_color=theme.TEXT,
                                           button_color=theme.ACCENT_DIM)
        saved_bind = cfg.get("binding_rate", 50)
        self.bind_rate.set(str(saved_bind) if type(saved_bind) is int and saved_bind in BIND_RATES else "—")
        self.bind_rate.pack(side="left", padx=12)
        muted(guard, "По умолчанию 50 Гц. При изменении пересоберите обе платы. "
                     "На рабочий Packet Rate эта настройка не влияет.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        self.disc_var = tk.IntVar(value=cfg.get("disconnect_sec", 0))
        row = labeled_spin(guard, "DISCONNECT: таймаут потери связи, сек "
                                  "(0 = штатный, по пакетрейту)", self.disc_var, 0, 600)
        row.pack(anchor="w", padx=theme.PAD, pady=(4, theme.PAD))

        relay = card(self)
        relay.pack(fill="x", pady=(0, theme.PAD))
        head = ctk.CTkFrame(relay, fg_color="transparent")
        head.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        h1(head, "RELAY — LED приёмника по AUX").pack(side="left")
        self.relay_var = tk.BooleanVar(value=cfg.get("relay_enabled", False))
        ctk.CTkSwitch(head, text="", variable=self.relay_var,
                      progress_color=theme.ACCENT).pack(side="right")
        muted(relay, "LED приёмника Nano (GPIO16) загорается на выбранной позиции "
                     "канала: маяк для поиска модели или индикатор режима. "
                     "Пока RELAY активен, LED не показывает статус связи.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        rgrid = ctk.CTkFrame(relay, fg_color="transparent")
        rgrid.pack(fill="x", padx=theme.PAD, pady=theme.PAD)
        self.relay_ch = tk.IntVar(value=cfg.get("relay_led_channel", 8))
        self.relay_pos = tk.IntVar(value=cfg.get("relay_led_pos", 31))
        labeled_spin(rgrid, "Канал CH6..CH12", self.relay_ch, 1, 16
                     ).grid(row=0, column=0, sticky="w", pady=3)
        labeled_spin(rgrid, "Позиция (N*10+позиция, 31 = 3-поз., поз.1)",
                     self.relay_pos, 11, 99).grid(row=1, column=0, sticky="w", pady=3)
        self.relay_inv = tk.BooleanVar(value=cfg.get("relay_led_mode", 0) == 1)
        ctk.CTkCheckBox(rgrid, text="Инверсия", variable=self.relay_inv,
                        fg_color=theme.ACCENT, hover_color=theme.ACCENT_HOVER,
                        text_color=theme.TEXT,
                        font=theme.FONT_BODY).grid(row=2, column=0, sticky="w", pady=3)

        fs = card(self)
        fs.pack(fill="x", pady=(0, theme.PAD))
        head = ctk.CTkFrame(fs, fg_color="transparent")
        head.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        h1(head, "FAILSAFE — поведение при потере связи").pack(side="left")
        self.fs_var = tk.BooleanVar(value=cfg.get("failsafe_enabled", False))
        ctk.CTkSwitch(head, text="", variable=self.fs_var,
                      progress_color=theme.ACCENT).pack(side="right")
        muted(fs, "Две стадии: сначала удержание последних значений (hold), через "
                  "задержку — подмена до 4 каналов (абсолют 988–2012 мкс или дельта "
                  "±900). Канал управления: низ = фейлсейф выкл (работает фейлсейф "
                  "полётника), середина = по потере связи, верх = принудительно "
                  "(проверка на столе).",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        fgrid = ctk.CTkFrame(fs, fg_color="transparent")
        fgrid.pack(fill="x", padx=theme.PAD, pady=theme.PAD)
        self.fs_ch = tk.IntVar(value=cfg.get("failsafe_channel", 12))
        self.fs_delay = tk.IntVar(value=cfg.get("failsafe_delay_ms", 5000))
        labeled_spin(fgrid, "Отдельный канал управления CH6..CH12", self.fs_ch, 1, 16
                     ).grid(row=0, column=0, sticky="w", pady=3)
        labeled_spin(fgrid, "Задержка hold, мс", self.fs_delay, 0, 60000
                     ).grid(row=1, column=0, sticky="w", pady=3)
        self.fs_pairs = []
        for i in range(4):
            ch_var = tk.IntVar(value=cfg.get("fs_ch%d" % (i + 1), 0))
            val_var = tk.IntVar(value=cfg.get("fs_val%d" % (i + 1), 0))
            self.fs_pairs.append((ch_var, val_var))
            pair = ctk.CTkFrame(fgrid, fg_color="transparent")
            muted(pair, "Канал %d (0 = выкл):" % (i + 1)).pack(side="left")
            number(pair, ch_var, 0, 16, width=4).pack(side="left", padx=10, ipady=4)
            muted(pair, "значение:").pack(side="left")
            number(pair, val_var, -900, 2012, step=25).pack(side="left", padx=10, ipady=4)
            pair.grid(row=2 + i, column=0, sticky="w", pady=2)

        tp = card(self)
        tp.pack(fill="x", pady=(0, theme.PAD))
        head = ctk.CTkFrame(tp, fg_color="transparent")
        head.pack(fill="x", padx=theme.PAD, pady=(theme.PAD, 4))
        h1(head, "TX_POWER — мощность по переключателю").pack(side="left")
        self.tp_var = tk.BooleanVar(value=cfg.get("txpower_enabled", False))
        ctk.CTkSwitch(head, text="", variable=self.tp_var,
                      progress_color=theme.ACCENT).pack(side="right")
        muted(tp, "До 6 позиций, мВт на позицию; число позиций = значения до "
                  "первого нуля. Отрицательное = динамическая мощность с потолком "
                  "(включите Dynamic Power в LUA; для фиксированных — выключите).",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD)
        tgrid = ctk.CTkFrame(tp, fg_color="transparent")
        tgrid.pack(fill="x", padx=theme.PAD, pady=theme.PAD)
        self.tp_ch = tk.IntVar(value=cfg.get("txpower_channel", 12))
        labeled_spin(tgrid, "Канал управления CH6..CH16", self.tp_ch, 1, 16
                     ).grid(row=0, column=0, sticky="w", pady=3)
        self.tp_vals = []
        prow = ctk.CTkFrame(tgrid, fg_color="transparent")
        for i in range(6):
            var = tk.IntVar(value=cfg.get("txpower_p%d" % (i + 1), 0))
            self.tp_vals.append(var)
            muted(prow, "П%d:" % (i + 1)).pack(side="left", padx=(8 if i else 0, 2))
            number(prow, var, -10000, 10000, width=7, step=50).pack(side="left", ipady=4)
        prow.grid(row=1, column=0, sticky="w", pady=3)

        bottom = ctk.CTkFrame(self, fg_color="transparent")
        bottom.pack(fill="x", pady=(0, theme.PAD))
        self.error_label = ctk.CTkLabel(bottom, text="", font=theme.FONT_SMALL,
                                        text_color=theme.DANGER, justify="left")
        self.error_label.pack(anchor="w", pady=(0, 6))
        accent_button(bottom, "Сохранить параметры связи", self.save,
                      height=40).pack(anchor="w")
        self.refresh_keys()

    def refresh_keys(self):
        labels = self.app.vault_key_labels()
        if labels:
            self.key_box.configure(values=labels)
            if self.key_var.get() not in labels:
                saved = self.app.cfg.get("binding_label")
                self.key_var.set(saved if saved in labels else labels[0])
            self._key_picked(self.key_var.get())
        else:
            self.key_box.configure(values=["— откройте хранилище —"])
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
            "failsafe_enabled": self.fs_var.get(),
            "failsafe_channel": self.fs_ch.get(),
            "failsafe_delay_ms": self.fs_delay.get(),
            "txpower_enabled": self.tp_var.get(),
            "txpower_channel": self.tp_ch.get(),
        }
        for i, (ch_var, val_var) in enumerate(self.fs_pairs):
            cfg["fs_ch%d" % (i + 1)] = ch_var.get()
            cfg["fs_val%d" % (i + 1)] = val_var.get()
        for i, var in enumerate(self.tp_vals):
            cfg["txpower_p%d" % (i + 1)] = var.get()
        return cfg

    def save(self):
        self.error_label.configure(text="", text_color=theme.DANGER)
        try:
            values = self.collect()
        except tk.TclError:
            self.error_label.configure(text="Проверьте числовые поля.")
            return
        if self.app.save_link_config(values, self.error_label):
            self.error_label.configure(text="Параметры записаны в super_defines.txt",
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
        box.place(relx=.5, rely=.44, anchor="center")
        exists = self.app.vault.exists()
        ctk.CTkLabel(box, text="", image=theme.icon("lock", 28), fg_color=theme.ACCENT_DIM,
                     width=50, height=50, corner_radius=14).pack(anchor="w", padx=28, pady=(28, 16))
        title(box, "Хранилище ключей" if exists else "Создание хранилища").pack(
            anchor="w", padx=28, pady=(0, 8))
        muted(box, "Хранилище защищено паролем, а не привязкой к ПК. "
                   "Новый пароль — от 12 символов. Автоблокировка через 5 минут бездействия.",
              wraplength=600, justify="left").pack(anchor="w", padx=28)
        self._pass = entry(box, show="•", placeholder_text="Парольная фраза")
        self._pass.pack(padx=28, pady=(22, 8), fill="x")
        self._pass.bind("<Return>", lambda _e: self._unlock())
        self._msg = ctk.CTkLabel(box, text="", text_color=theme.DANGER,
                                 font=theme.FONT_SMALL)
        self._msg.pack(anchor="w", padx=28)
        accent_button(box, "Открыть" if exists else "Создать",
                      self._unlock, height=42).pack(padx=28, pady=(4, 28), anchor="w")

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
        ghost_button(top, "Закрыть хранилище", self._lock).pack(side="right")
        ghost_button(top, "Сменить пароль", self._change_password).pack(side="right", padx=8)
        if self.app.vault.legacy:
            muted(self._body, "Старый формат. Смена пароля обновит его до scrypt + AES-256-GCM. "
                  "Старые версии приложения не откроют новый файл.",
                  wraplength=640, justify="left").pack(anchor="w", pady=(0, 10))

        add = card(self._body)
        add.pack(fill="x", pady=(0, theme.PAD))
        h2(add, "Новый ключ пары TX + RX").pack(anchor="w", padx=theme.PAD, pady=(theme.PAD, 4))
        muted(add, "Пустые поля заполнятся автоматически. Название пары открыто, фраза хранится в vault.dat.",
              wraplength=720, justify="left").pack(anchor="w", padx=theme.PAD, pady=(0, 8))
        row = ctk.CTkFrame(add, fg_color="transparent")
        row.pack(fill="x", padx=theme.PAD)
        self._generate_button = accent_button(row, "Сгенерировать ключ", self._generate, height=38)
        self._generate_button.pack(side="right")
        self._label = entry(row, placeholder_text="Название пары", width=160)
        self._label.pack(side="left", expand=True, fill="x")
        self._phrase = entry(row, placeholder_text="Своя фраза", show="•", width=150)
        self._phrase.pack(side="left", padx=8, expand=True, fill="x")
        self._key_status = muted(add, "", wraplength=720, justify="left", anchor="w")
        self._key_status.pack(fill="x", padx=theme.PAD, pady=(4, 8))

        self._list = ctk.CTkScrollableFrame(self._body, fg_color="transparent")
        self._list.pack(fill="both", expand=True)
        self._reload_list()

    def _reload_list(self):
        for child in self._list.winfo_children():
            child.destroy()
        for i, key in enumerate(self.app.vault.keys()):
            row = card(self._list)
            row.pack(fill="x", pady=4)
            h2(row, key["label"]).pack(side="left", padx=theme.PAD, pady=10)
            muted(row, time.strftime("%d.%m.%Y", time.localtime(key["created"]))
                  ).pack(side="left", padx=6)
            preview = muted(row, MASK)
            preview.pack(side="left", padx=12)
            ghost_button(row, "Удалить", lambda n=i: self._delete(n),
                         width=90).pack(side="right", padx=theme.PAD)
            btn = ghost_button(row, "Показать", None, width=100)
            btn.pack(side="right")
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
        self._key_status.configure(text=f"Ключ «{label}» сохранён и выбран. Сохраните параметры в «Связи» "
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


class ProfilesPage(ctk.CTkScrollableFrame):
    PROFILES = [
        ("Без автоподбора", "AUTO_TUNE выключен, вся сетка 2100–2700 МГц, штатный таймаут разрыва.",
         {"autotune_enabled": False, "dual_enabled": False, "lock_rate_armed": True,
          "disconnect_sec": 0, "relay_enabled": False}),
        ("Весь диапазон", "Постоянный AUTO_TUNE, 2100–2700 МГц. Телеметрия Std (1:4).",
         {"autotune_enabled": True, "dual_enabled": False, "autotune_channel": 17,
          "band1_min": GRID_MIN, "band1_max": GRID_MAX, "band2_min": 0, "band2_max": 0,
          "custom_min": 0, "custom_max": 0,
          "lock_rate_armed": True, "disconnect_sec": 0, "relay_enabled": False}),
        ("Два участка", "CH7 в среднем положении — автоподбор в пределах двух "
                         "участков 2100–2350 и 2450–2700 МГц плюс SYNC 2403,125 МГц.",
         {"autotune_enabled": True, "dual_enabled": False, "autotune_channel": 7,
          "band1_min": GRID_MIN, "band1_max": 2350, "band2_min": 2450, "band2_max": GRID_MAX,
          "custom_min": 0, "custom_max": 0,
          "lock_rate_armed": True, "disconnect_sec": 0, "relay_enabled": False}),
        ("SWITCH по CH7", "2400–2430 / 2455–2480 МГц и общий SYNC. В середине — по очереди.",
         {"autotune_enabled": True, "dual_enabled": True, "autotune_channel": 7,
          "band1_min": 2400, "band1_max": 2430, "band2_min": 2455, "band2_max": 2480,
          "custom_min": 0, "custom_max": 0, "lock_rate_armed": True}),
    ]

    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        title(self, "Профили связи").pack(anchor="w", pady=(0, theme.PAD))
        for name, desc, values in self.PROFILES:
            frame = card(self)
            frame.pack(fill="x", pady=(0, theme.PAD))
            ctk.CTkLabel(frame, text="", image=theme.icon("profile", 26), width=50,
                         height=50, fg_color=theme.BG_CARD_HOVER, corner_radius=12
                         ).pack(side="left", padx=theme.PAD)
            accent_button(frame, "Применить",
                          lambda v=values: self._apply(v), width=135
                          ).pack(side="right", padx=theme.PAD)
            info = ctk.CTkFrame(frame, fg_color="transparent")
            info.pack(fill="x", expand=True, pady=24)
            h1(info, name).pack(anchor="w", pady=(0, 4))
            description = muted(info, desc, wraplength=510, justify="left")
            description.pack(anchor="w")
            info.bind("<Configure>", lambda e, w=description: w.configure(
                wraplength=min(740, max(340, e.width - 6))))

    def _apply(self, values):
        self.app.apply_profile(values)


class ConsolePage(ctk.CTkFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        top = ctk.CTkFrame(self, fg_color="transparent")
        top.pack(fill="x", pady=(0, 8))
        title(top, "Консоль").pack(side="left")
        ghost_button(top, "Очистить", self.clear, width=110).pack(side="right")
        self.text = ctk.CTkTextbox(self, fg_color=theme.BG_CARD, border_width=1,
                                   border_color=theme.BORDER, border_spacing=14,
                                   text_color=theme.TEXT, font=theme.FONT_MONO,
                                   corner_radius=theme.CORNER, wrap="none")
        self.text.pack(fill="both", expand=True)
        self.text.configure(state="disabled")

    def append(self, line):
        self.text.configure(state="normal")
        self.text.insert("end", line + "\n")
        self.text.see("end")
        self.text.configure(state="disabled")

    def clear(self):
        self.text.configure(state="normal")
        self.text.delete("1.0", "end")
        self.text.configure(state="disabled")
