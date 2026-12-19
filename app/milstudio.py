#!/usr/bin/env python3
"""«Зарница» — десктопное приложение для сборки и прошивки пары
RadioMaster TX12 или BETAFPV Micro 1W (TX) + SpeedyBee или BETAFPV Nano (RX) с функциями AUTO_TUNE,
LOCK_RATE_WHEN_ARMED, DISCONNECT, RELAY и TX_POWER.

Запуск из репозитория:  python app/milstudio.py
Иконки для .exe:        python app/icon_gen.py
"""

import ipaddress
import json
import os
import struct
import sys
import textwrap
import time
import tkinter as tk
from tkinter import messagebox

from cryptography.exceptions import InvalidTag

import customtkinter as ctk
from PIL import Image, ImageTk

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import theme
import backend
import config_gen
import icon_gen
from controls import Button, ghost_button, row, rule
from devices import TRANSMITTERS
from diagnostics import BlackBox, build_expectation, twin
from bench_page import BenchPage
from motion import Motion, Shimmer
from vault import Vault, VaultError
from catalog import DevicesPage
from pages import LinkPage, VaultPage, ProfilesPage, ConsolePage

APP_NAME = "Зарница"
SETTINGS_NAME = "settings.json"
SETTINGS_ERROR = ("Не удалось прочитать settings.json. Восстановите файл или перенесите "
                  "его в резервную копию и перезапустите программу. Запись заблокирована.")
VAULT_NAME = "vault.dat"
IDLE_SECONDS = 5 * 60

NAV = [
    ("devices", "Устройства", "tx"),
    ("link", "Связь", "radio"),
    ("bench", "Стенд", "scope"),
    ("vault", "Ключи", "key"),
    ("profiles", "Профили", "profile"),
    ("console", "Консоль", "terminal"),
]


def app_dir():
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


class MilStudio(ctk.CTk):
    _step_count = 0
    _publish_preset = None
    _publish_key = None

    def __init__(self):
        super().__init__()
        theme.setup(self)
        self.motion = Motion(self)
        self.title(APP_NAME)
        width = min(1400, self.winfo_screenwidth() - 50)
        height = min(890, self.winfo_screenheight() - 80)
        self.geometry(f"{width}x{height}")
        self.minsize(880, 640)
        self.configure(fg_color=theme.BG_APP)
        self.emblem = None
        icon_png = os.path.join(app_dir(), "assets", "icon.png")
        if os.path.isfile(icon_gen.MARK):
            mark = icon_gen.draw(256)
        elif os.path.isfile(icon_png):
            with Image.open(icon_png) as image:
                mark = image.convert("RGBA")
        else:
            mark = None
        if mark is not None:
            self.iconphoto(True, ImageTk.PhotoImage(mark))
            self.emblem = theme.image("mark", 45) or ctk.CTkImage(light_image=mark, size=(45, 45))

        self.repo_root = backend.find_repo_root()
        self.vault = Vault(os.path.join(app_dir(), VAULT_NAME))
        self.cfg = self._load_settings()
        self.blackbox = BlackBox(app_dir())
        self._queue = []
        self._queue_cancelled = False
        self._running = False
        self._publish_preset = None
        self._publish_key = None

        self.runner = backend.Runner(
            self.repo_root or os.getcwd(),
            on_line=lambda line: self.after(0, self.log, line),
            on_done=lambda ok, summary: self.after(0, self._step_done, ok, summary))

        self._build_layout()
        self._last_activity = time.monotonic()
        self.bind_all("<KeyPress>", self._activity, add="+")
        self.bind_all("<ButtonPress>", self._activity, add="+")
        self.bind("<MouseWheel>", self._wheel, add="+")
        if sys.platform.startswith("linux"):
            for event in ("<Button-4>", "<Button-5>"):
                self.bind(event, self._wheel, add="+")
        self.after(1000, self._check_idle)
        self._show("devices")
        if self.repo_root is None:
            self.log("!! Репозиторий с прошивкой не найден рядом с приложением. "
                     "Положите «Зарницу» рядом с папками firmware/ и flasher/.")
        else:
            self.log("Репозиторий: " + self.repo_root)
        if self.settings_error:
            self.log("!! " + SETTINGS_ERROR)
        elif self.cfg.get("failsafe_enabled"):
            self.log("!! " + config_gen.LEGACY_FAILSAFE_WARNING)

    # ---------- каркас окна ----------

    def _build_layout(self):
        header = ctk.CTkFrame(self, fg_color=theme.BG_HEADER, corner_radius=0)
        header.pack(fill="x")
        header.grid_columnconfigure((0, 2), weight=1, uniform="sides")
        logo = ctk.CTkLabel(header, text="  " + APP_NAME.upper(), font=theme.FONT_H1,
                            image=self.emblem, compound="left", text_color=theme.TEXT)
        logo.grid(row=0, column=0, sticky="w", padx=(22, 0), pady=15)
        self.vault_button = ghost_button(header, "Хранилище", lambda: self._show("vault"),
                                         image=theme.icon("lock"), width=148)
        self.vault_button.grid(row=0, column=2, sticky="e", padx=(0, 24))
        navigation = row(header)
        navigation.grid(row=0, column=1)
        self.nav_buttons = {}
        for key, label, icon in NAV:
            btn = Button(navigation, label, lambda k=key: self._show(k), kind="nav",
                         image=theme.icon(icon, 23), font=theme.FONT_H2, height=42, corner_radius=12)
            btn.pack(side="left", padx=3)
            self.nav_buttons[key] = btn
        self._compact = None
        tk.Misc.bind(header, "<Configure>", self._resize, "+")
        rule(self)

        footer = ctk.CTkFrame(self, fg_color=theme.BG_HEADER, corner_radius=0)
        footer.pack(side="bottom", fill="x")
        rule(footer)
        bar = row(footer)
        bar.pack(fill="x", padx=24, pady=9)
        self.effects = ctk.CTkSwitch(bar, text="Анимация", width=124, height=24,
                                     switch_width=36, switch_height=20, font=theme.FONT_SMALL,
                                     text_color=theme.TEXT_MUTED, command=self._toggle_motion)
        self.effects.select()
        self.effects.pack(side="right")
        self.progress = Shimmer(bar, theme.BG_HEADER)
        self.status = ctk.CTkLabel(bar, text="", font=theme.FONT_SMALL, height=26, anchor="w",
                                   text_color=theme.TEXT_MUTED, cursor="hand2", justify="left")
        self.status.bind("<Button-1>", lambda _: self._show("console"))
        self.status.pack(side="left", fill="x")
        self._set_status("Готово к работе", theme.SUCCESS)

        self.container = ctk.CTkFrame(self, fg_color=theme.BG_APP, corner_radius=0)
        self.container.pack(fill="both", expand=True, padx=26, pady=(22, 18))
        self.current_page = None
        self.pages = {
            "devices": DevicesPage(self.container, self),
            "link": LinkPage(self.container, self),
            "bench": BenchPage(self.container, self),
            "vault": VaultPage(self.container, self),
            "profiles": ProfilesPage(self.container, self),
            "console": ConsolePage(self.container, self),
        }

    def _resize(self, event):
        width = self._reverse_window_scaling(event.width)
        compact = width < 1140
        if compact != self._compact:
            self._compact = compact
            for name, _, icon in NAV:
                self.nav_buttons[name].configure(
                    image=theme.icon(icon, 20 if compact else 23), compound="top" if compact else "left",
                    anchor="center", height=57 if compact else 42, border_spacing=4 if compact else 7,
                    font=(theme.FONT_FAMILY, 13 if compact else 14, "bold"), corner_radius=9 if compact else 12)
            self.container.pack_configure(padx=14 if compact else 26,
                                          pady=(13, 11) if compact else (22, 18))
        self.status.configure(wraplength=max(340, width - 430))

    def _toggle_motion(self):
        self.motion.set_enabled(bool(self.effects.get()))

    def _wheel(self, event):
        # Handle vertical scrolling before CTk's global wheel binding. Leave
        # native text widgets and horizontal (shift + wheel) scrolling alone.
        if event.state & 1:
            return
        widget = event.widget
        while isinstance(widget, tk.Misc) and not isinstance(widget, tk.Text):
            if isinstance(widget, ctk.CTkScrollableFrame):
                canvas = widget._parent_canvas
                if canvas.yview() != (0.0, 1.0):
                    if event.num in (4, 5):
                        lines = -1 if event.num == 4 else 1
                    else:
                        lines = -event.delta / (6 if sys.platform == "darwin" else 120)
                    self.motion.scroll(canvas, pixels=self._apply_window_scaling(84) * lines)
                return "break"
            widget = widget.master

    def _show(self, key):
        if key != "bench":
            self.pages["bench"].stop()
        else:
            self.pages["bench"].refresh()
        if key != "vault" and self.pages["vault"].winfo_manager():
            self.pages["vault"].refresh()  # Clear any revealed text and inputs.
        if key == "devices":
            self.pages["devices"].show_catalog()
        moved = self.current_page is not None and self.current_page != key
        self.current_page = key
        self.motion.stop(self.container)
        for name, page in self.pages.items():
            if name == key:
                page.place(x=0, y=0, relwidth=1, relheight=1)
            else:
                page.place_forget()
        for name, btn in self.nav_buttons.items():
            btn.select(name == key)
        if moved and self.motion.enabled:
            start = time.perf_counter()

            def reveal(now, animate):
                t = min(1, (now - start) / .36) if animate else 1
                self.pages[key].place(x=0, y=round(12 * (1 - t)**3), relwidth=1, relheight=1)
                return t < 1

            self.motion.run(self.container, reveal)

    def _set_status(self, text, color):
        self.status.configure(text="● " + text, text_color=color)

    def _end_progress(self):
        if self._step_count:
            self.progress.set()
            self.progress.pack_forget()
            self._step_count = 0

    # ---------- настройки ----------

    def _settings_path(self):
        return os.path.join(app_dir(), SETTINGS_NAME)

    def _load_settings(self):
        self.settings_error = False
        try:
            if self.repo_root is not None:
                self._link_files = config_gen.LinkFiles(self.repo_root, self._settings_path())
            with open(self._settings_path(), encoding="utf-8") as f:
                settings = json.load(f)
            if not isinstance(settings, dict):
                raise ValueError
            settings.pop("binding_phrase", None)
            # Validate before constructing Tk variables: BooleanVar coerces
            # strings, and a non-integer fast_mask breaks the entire window.
            for key, value in settings.items():
                if key in ("callsign", "binding_label"):
                    if not isinstance(value, str) or "\0" in value:
                        raise ValueError
                    value.encode("utf-8")
                elif key.endswith("_enabled") or key == "lock_rate_armed":
                    if type(value) is not bool:
                        raise ValueError
                elif (key.startswith(("band1_", "band2_", "custom_", "relay_led_", "txpower_"))
                      or key in ("fast_mask", "binding_rate", "autotune_channel", "disconnect_sec")):
                    if type(value) is not int:
                        raise ValueError
            config_gen.fast_mask(settings)
            return settings
        except FileNotFoundError:
            return {}
        except (ValueError, OSError, RecursionError):
            self.settings_error = True
            return {}

    # ---------- хранилище ----------

    def _activity(self, _event=None):
        self._last_activity = time.monotonic()

    def _check_idle(self):
        if self.vault.is_open and time.monotonic() - self._last_activity >= IDLE_SECONDS:
            self.lock_vault()
        self.after(1000, self._check_idle)

    def lock_vault(self):
        self.vault.lock()
        if self._queue:
            # Let the in-flight step finish, but remember it isn't the last
            # requested step. Never keep the discarded jobs for a later unlock.
            self._queue.clear()
            self._queue_cancelled = True
            self.log("Хранилище закрыто: ожидающие операции отменены.")
            self._set_status("Текущий этап выполняется, остальные отменены", theme.WARNING)
        self.pages["link"].refresh_keys()
        self.pages["vault"].refresh()
        self.vault_button.configure(image=theme.icon("lock"), text="Хранилище")
        self.pages["devices"].refresh()

    def vault_key_labels(self):
        if not self.vault.is_open:
            return []
        return [k["label"] for k in self.vault.keys()]

    def vault_phrase(self, label):
        if not self.vault.is_open:
            return None
        for key in self.vault.keys():
            if key["label"] == label:
                return key["phrase"]
        return None

    def on_vault_opened(self, select_label=None):
        self._activity()
        if select_label is not None:
            self.pages["link"].key_var.set(select_label)
        self.pages["link"].refresh_keys()
        self.vault_button.configure(image=theme.icon("open"), text="Открыто")
        self.pages["devices"].refresh()

    # ---------- операции ----------

    @property
    def operation_pending(self):
        return self._running or self.runner.busy or bool(self._queue)

    def log(self, line):
        self.pages["console"].append(line)
        if line.startswith("!! "):
            self._set_status(textwrap.shorten(line[3:], 94, placeholder="…") + "   ·   Консоль →", theme.DANGER)
        elif self._step_count and self._running and not self._queue_cancelled and line.startswith("→ "):
            self._set_status(f"Этап {self.progress.step} из {self._step_count}   ·   {line[2:]}", theme.ACCENT)

    def apply_profile(self, values):
        if self.operation_pending:
            self.log("!! Дождитесь завершения текущей операции")
            return
        link = self.pages["link"]
        try:
            draft = link.collect()
        except (tk.TclError, ValueError):
            self.log("!! Перед выбором профиля проверьте числовые поля на вкладке «Связь».")
            return
        draft.pop("binding_phrase", None)
        draft.update(values)
        link.destroy()
        self.pages["link"] = LinkPage(self.container, self, draft)
        self._show("link")
        self.pages["link"].error_label.configure(
            text="Профиль ещё не сохранён. Проверьте параметры и нажмите «Сохранить параметры связи».",
            text_color=theme.WARNING)

    def save_link_config(self, cfg, error_label):
        if self.settings_error:
            error_label.configure(text=SETTINGS_ERROR)
            return False
        if self.repo_root is None:
            error_label.configure(text="Не удалось сохранить настройки: репозиторий не найден")
            return False
        if self.operation_pending:
            error_label.configure(text="Дождитесь завершения текущей операции")
            return False
        errors = config_gen.validate(cfg)
        if errors:
            error_label.configure(text="\n".join(errors))
            return False
        if self.cfg.get("failsafe_enabled"):
            revision = self.vault.revision
            if not messagebox.askyesno(
                    APP_NAME, config_gen.LEGACY_FAILSAFE_WARNING +
                    "\n\nУдалить устаревшие настройки FAILSAFE и сохранить профиль без подмены каналов?",
                    parent=self, default=messagebox.NO, icon=messagebox.WARNING):
                return False
            if revision is not self.vault.revision:
                error_label.configure(text="Откройте хранилище и выберите ключ повторно.")
                return False
        # The full form excludes obsolete hold and channel overrides.
        public = {k: v for k, v in cfg.items() if k != "binding_phrase"}
        try:
            settings = json.dumps(public, ensure_ascii=False, indent=2)
            self._link_files.write(config_gen.render(public), settings)
        except FileExistsError:
            error_label.configure(text="Файлы настроек изменены или заняты. "
                                       "Проверьте их и перезапустите программу.")
            return False
        except config_gen.RecoveryError:
            error_label.configure(text="Не удалось восстановить super_defines.txt. Перед сборкой проверьте "
                                       "этот файл и папку firmware/super_defines.txt.saving.")
            return False
        except (OSError, TypeError, ValueError, RuntimeError):
            error_label.configure(text="Не удалось сохранить настройки. Проверьте доступ к файлам.")
            return False
        self.cfg = public
        self.log("Записан " + self._link_files.flags)
        self._set_status("Параметры связи сохранены", theme.SUCCESS)
        return True

    def _ensure_config(self, build=True):
        if self.settings_error:
            self.log("!! " + SETTINGS_ERROR)
            return False
        if self.repo_root is None:
            self.log("!! Репозиторий не найден")
            return False
        if self.operation_pending or self.pages["bench"].active:
            self.log("!! Дождитесь завершения текущей операции")
            return False
        if self.cfg.get("failsafe_enabled"):
            self.log("!! " + config_gen.LEGACY_FAILSAFE_WARNING)
            return False
        label = self.cfg.get("binding_label")
        phrase = self.vault_phrase(label)
        if not phrase or self.pages["link"].key_var.get() != label:
            self.log("!! Откройте хранилище, выберите ключ и сохраните параметры связи.")
            return False
        try:
            current = self.pages["link"].collect()
            # Also catch unsaved RELAY, power, timeout and callsign edits:
            # those are build options, not part of the wire profile in zn-link.
            flags = config_gen.render(self.cfg)
            if config_gen.validate(current) or config_gen.render(current) != flags:
                raise ValueError
        except (TypeError, ValueError, tk.TclError):
            self.log("!! Перед сборкой или проверкой пары сохраните настройки на вкладке «Связь».")
            return False
        if build:
            try:
                if config_gen.validate(dict(self.cfg, binding_phrase=phrase)):
                    raise ValueError
                self._link_files.write(flags)
            except (OSError, TypeError, ValueError):
                self.log("!! Не удалось записать super_defines.txt. Проверьте параметры связи и доступ к файлу.")
                return False
        return True

    def build(self, preset):
        self._start([preset], publish=True)

    def flash(self, preset, page):
        self._start([preset], page, build=False)

    def build_and_flash(self, preset, page):
        self._start([preset], page)

    def flash_pair(self, page):
        self._start(self.pages["devices"].selected_pair(), page)

    def reset_wifi(self, preset):
        if self.operation_pending or self.pages["bench"].active:
            self.log("!! Дождитесь завершения текущей операции")
            return
        address = self.pages["devices"].flash.address(preset)
        try:
            ipaddress.IPv4Address(address)
        except ValueError:
            self.log("!! Проверьте IPv4-адрес для " + preset)
            return
        role = "TX" if preset in TRANSMITTERS else "RX"
        self._step_count = 1
        self._running = self.runner.reset_wifi(address, role)
        if not self._running:
            self._step_count = 0
            return
        self.progress.pack(side="right", fill="x", expand=True, padx=24)
        self.progress.set(1, 1)
        self._set_status("Выполняется операция…", theme.ACCENT)

    def check_pair(self):
        self._start(self.pages["devices"].selected_pair(), build=False)

    def _start(self, presets, page=None, build=True, publish=False):
        selected = {d.preset for d in self.pages["devices"].selected.values() if d.preset}
        if not selected.issuperset(presets):
            self.log("!! Выберите устройство с профилем прошивки")
            return
        if not self._ensure_config(build):
            return
        label = self.cfg["binding_label"]
        revision = self.vault.revision
        try:
            settings = build_expectation(self.cfg)
            if len(presets) == 2:
                for hz in config_gen.RATES:
                    for mode in ("Wide", "Hybrid"):
                        for ratio in (2, 4, 8, 16):
                            twin(presets, self.cfg, hz=hz, mode=mode, ratio=ratio)
                alternative = "SNAPSHOT" if self.cfg.get("snapshot") else "Hybrid"
                self.log(f"Модель пары: 3–44 Гц, CH1–12, Wide и {alternative}, 1:2–1:16 — проверено")
        except (ValueError, TypeError) as exc:
            self.log("!! Стенд: " + str(exc))
            return
        if build or len(presets) == 2:
            try:
                cases = self.blackbox.replay()
                self.log(f"Чёрный ящик: повторено сценариев диагностики — {len(cases)}")
            except (OSError, ValueError, RecursionError):
                self.log("!! Стенд: не удалось повторить сценарии. Проверьте bench-cases.json.")
                return
        steps = []
        for preset in presets:
            if build:
                steps.append(lambda p=preset: self.runner.build(p))
                if publish:
                    steps.append(lambda p=preset: self._seal_for_folder(p, label, settings))
                else:
                    steps.append(lambda p=preset: self.runner.seal(
                        p, self.vault.firmware_key(label, p),
                        bytes.fromhex(config_gen.binding_id(self.vault_phrase(label))), settings))
        # Finish BOTH builds and authenticate both images before either write.
        # A failed second build must not leave the first module updated.
        if len(presets) == 2:
            tx, rx = presets
            steps.append(lambda: self.runner.verify_pair(
                tx, rx, self.vault.firmware_key(label, tx) + self.vault.firmware_key(label, rx),
                settings))
        # Both endpoints must be usable without switching a cable or AP in
        # the middle of the queue. Otherwise only the first board gets updated.
        endpoints = set()
        for preset in presets if page is not None else ():
            if page.use_wifi(preset):
                address = page.address(preset)
                try:
                    ipaddress.IPv4Address(address)
                except ValueError:
                    self.log("!! Проверьте IPv4-адрес для " + preset)
                    return
                endpoint = ("WiFi", address)
                steps.append(lambda p=preset, ip=address:
                             self.runner.flash_wifi(p, self.vault.firmware_key(label, p), ip, settings))
            else:
                port = page.selected_port(preset)
                if not port:
                    self.log("!! Не выбран последовательный порт для " + preset)
                    return
                endpoint = ("UART", os.path.normcase(port))
                steps.append(lambda p=preset, pt=port, erase=page.erase(preset):
                             self.runner.flash_uart(p, self.vault.firmware_key(label, p), pt, erase, settings))
            if endpoint in endpoints:
                self.log("!! Для пары нужны разные порты или IP. При одном подключении прошивайте платы по одной.")
                return
            endpoints.add(endpoint)

        # Store only public choices, never key material or a UID in queued steps.
        self._queue.extend((revision, label, step) for step in steps)
        self._step_count = len(steps)
        self._pump()

    def _pump(self):
        if self._running or not self._queue:
            return
        revision, label, step = self._queue.pop(0)
        if (revision is not self.vault.revision or not self.vault.is_open
                or label != self.cfg.get("binding_label")
                or label != self.pages["link"].key_var.get()):
            self.log("!! Хранилище или выбранная пара изменились — операция отменена")
            self._queue.clear()
            self._end_progress()
            self._set_status("Операция отменена", theme.DANGER)
            return
        self._running = step()
        if not self._running:
            self._queue.clear()
            self._end_progress()
            self._set_status("Не удалось запустить операцию. Откройте консоль.", theme.DANGER)
            return
        if self._step_count:
            self.progress.pack(side="right", fill="x", expand=True, padx=24)
            self.progress.set(self._step_count - len(self._queue), self._step_count)
        self._set_status("Выполняется операция…", theme.ACCENT)

    def _seal_for_folder(self, preset, label, settings):
        try:
            key = self.vault.firmware_key(label, preset)
            uid = bytes.fromhex(config_gen.binding_id(self.vault_phrase(label)))
        except (VaultError, TypeError, ValueError):
            self.log("!! Не удалось подготовить proshivka: откройте хранилище и ту же пару")
            return False
        self._publish_preset = preset
        self._publish_key = key
        started = self.runner.seal(preset, key, uid, settings)
        if not started:
            self._publish_preset = None
            self._publish_key = None
        return started

    def _flash_tools(self):
        root = self.repo_root or os.getcwd()
        added = []
        for path in (os.path.join(root, "firmware", "python"), os.path.join(root, "flasher")):
            if path not in sys.path:
                sys.path.insert(0, path)
                added.append(path)
        try:
            import milflasher
            import private_firmware
            return milflasher, private_firmware
        finally:
            for path in added:
                sys.path.remove(path)

    def _publish_firmware(self, preset, key):
        # Веб-страница ESP8285 принимает только сжатый .bin.gz, ESP32 — .bin.
        role = "tx" if preset in TRANSMITTERS else "rx"
        root = self.repo_root or os.getcwd()
        try:
            flasher, private = self._flash_tools()
            private.export_flashable(
                os.path.join(root, "flasher", "out", preset + ".znfw"),
                flasher.PRESETS[preset], key,
                os.path.join(root, "proshivka", role), preset)
        except (OSError, ValueError, KeyError, TypeError, struct.error, InvalidTag, VaultError):
            self.log("!! Не удалось записать proshivka/%s/%s.bin и .bin.gz" % (role, preset))
            return False
        side = "TX" if role == "tx" else "RX"
        if role == "rx":
            self.log("Прошивка %s: выберите proshivka/%s/%s.bin.gz и не распаковывайте его. "
                     "Рядом лежит %s.bin." % (side, role, preset, preset))
        else:
            self.log("Прошивка %s: выберите proshivka/%s/%s.bin. Рядом лежит %s.bin.gz."
                     % (side, role, preset, preset))
        return True

    def _step_done(self, ok, summary):
        self._running = False
        preset = self._publish_preset
        key = self._publish_key
        self._publish_preset = None
        self._publish_key = None
        self.log(("== " if ok else "!! ") + summary)
        if not ok or self._queue_cancelled:
            self._queue.clear()
            self._queue_cancelled = False
            self._end_progress()
            self._set_status("Операция отменена" if ok else "Ошибка · откройте консоль", theme.DANGER)
            return
        if preset and not self._publish_firmware(preset, key):
            self._end_progress()
            return
        if self._queue:
            self._pump()
        else:
            self._end_progress()
            self._set_status("Операция завершена", theme.SUCCESS)

    def destroy(self):
        self.motion.close()
        # CTk also schedules its own DPI, scaling and map callbacks. They
        # must not be dispatched into deleted widgets if Tk is reopened.
        for timer in self.tk.call("after", "info"):
            self.tk.call("after", "cancel", timer)
        super().destroy()

    def on_closing(self):
        self.pages["bench"].stop()
        self._queue.clear()
        self.vault.lock()
        self.runner.cancel()
        self.destroy()


def main():
    app = MilStudio()
    app.protocol("WM_DELETE_WINDOW", app.on_closing)
    app.mainloop()


if __name__ == "__main__":
    main()
