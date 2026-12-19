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
import sys
import time
import tkinter as tk
from tkinter import messagebox

import customtkinter as ctk
from PIL import Image, ImageTk

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import theme
import backend
import config_gen
import icon_gen
from diagnostics import BlackBox, build_expectation, twin
from bench_page import BenchPage
from vault import Vault
from catalog import DevicesPage
from pages import LinkPage, VaultPage, ProfilesPage, ConsolePage

APP_NAME = "Зарница"
SETTINGS_NAME = "settings.json"
SETTINGS_ERROR = ("Не удалось прочитать settings.json. Восстановите файл или перенесите "
                  "его в резервную копию и перезапустите программу. Запись заблокирована.")
VAULT_NAME = "vault.dat"
IDLE_SECONDS = 5 * 60

NAV = [
    ("devices", "Устройства"),
    ("link", "Связь"),
    ("bench", "Стенд"),
    ("vault", "Ключи"),
    ("profiles", "Профили"),
    ("console", "Консоль"),
]


def app_dir():
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


class MilStudio(ctk.CTk):
    def __init__(self):
        super().__init__()
        ctk.set_appearance_mode("light")
        self.title(APP_NAME)
        width = min(1380, self.winfo_screenwidth() - 50)
        height = min(860, self.winfo_screenheight() - 90)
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
            self.emblem = theme.image("mark", 39) or ctk.CTkImage(light_image=mark, size=(39, 39))

        self.repo_root = backend.find_repo_root()
        self.vault = Vault(os.path.join(app_dir(), VAULT_NAME))
        self.cfg = self._load_settings()
        self.blackbox = BlackBox(app_dir())
        self._queue = []
        self._queue_cancelled = False
        self._running = False

        self.runner = backend.Runner(
            self.repo_root or os.getcwd(),
            on_line=lambda line: self.after(0, self.log, line),
            on_done=lambda ok, summary: self.after(0, self._step_done, ok, summary))

        self._build_layout()
        self._last_activity = time.monotonic()
        self.bind_all("<KeyPress>", self._activity, add="+")
        self.bind_all("<ButtonPress>", self._activity, add="+")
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
        header = ctk.CTkFrame(self, fg_color=theme.BG_CARD, corner_radius=0)
        header.pack(fill="x")
        logo = ctk.CTkLabel(header, text="  " + APP_NAME.upper(), font=theme.FONT_H1,
                            image=self.emblem, compound="left", text_color=theme.TEXT)
        logo.pack(side="left", padx=(22, 30), pady=14)
        self.vault_button = ctk.CTkButton(
            header, text="Хранилище", image=theme.icon("lock"), width=122,
            command=lambda: self._show("vault"), fg_color="transparent",
            hover_color=theme.BG_CARD_HOVER, text_color=theme.TEXT, font=theme.FONT_SMALL)
        self.vault_button.pack(side="right", padx=(0, 16))

        self.nav_buttons = {}
        for key, label in NAV:
            btn = ctk.CTkButton(header, text=label, width=1, border_spacing=11,
                                command=lambda k=key: self._show(k),
                                fg_color="transparent", text_color=theme.TEXT,
                                hover_color=theme.BG_CARD_HOVER,
                                font=theme.FONT_H2, height=42, corner_radius=8)
            btn.pack(side="left", padx=2)
            self.nav_buttons[key] = btn

        ctk.CTkFrame(self, fg_color=theme.BORDER, corner_radius=0, height=1).pack(fill="x")
        self.status = ctk.CTkLabel(self, text="", font=theme.FONT_SMALL, height=30,
                                   text_color=theme.TEXT_MUTED, cursor="hand2")
        self.status.bind("<Button-1>", lambda _: self._show("console"))
        self.status.pack(side="bottom", padx=27, anchor="w")
        self._set_status("готов", theme.TEXT_MUTED)

        self.container = ctk.CTkFrame(self, fg_color=theme.BG_APP, corner_radius=0)
        self.container.pack(fill="both", expand=True, padx=24, pady=(20, 0))

        self.pages = {
            "devices": DevicesPage(self.container, self),
            "link": LinkPage(self.container, self),
            "bench": BenchPage(self.container, self),
            "vault": VaultPage(self.container, self),
            "profiles": ProfilesPage(self.container, self),
            "console": ConsolePage(self.container, self),
        }

    def _show(self, key):
        if key != "bench":
            self.pages["bench"].stop()
        else:
            self.pages["bench"].refresh()
        if key != "vault" and self.pages["vault"].winfo_manager():
            self.pages["vault"].refresh()  # Clear any revealed text and inputs.
        if key == "devices":
            self.pages["devices"].show_catalog()
        for name, page in self.pages.items():
            if name == key:
                page.place(relx=0, rely=0, relwidth=1, relheight=1)
            else:
                page.place_forget()
        for name, btn in self.nav_buttons.items():
            btn.configure(fg_color=theme.BG_CARD_HOVER if name == key else "transparent",
                          text_color=theme.ACCENT if name == key else theme.TEXT_MUTED)

    def _set_status(self, text, color):
        self.status.configure(text="● " + text, text_color=color)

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
            self._set_status("текущий шаг выполняется, остальные отменены", theme.WARNING)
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
            self._set_status(line[3:90] + "   ·   Консоль →", theme.DANGER)

    def apply_profile(self, values):
        if self.operation_pending:
            self.log("!! Дождитесь завершения текущей операции")
            return
        link = self.pages["link"]
        try:
            draft = link.collect()
        except (tk.TclError, ValueError):
            self.log("!! Проверьте числовые поля в «Связь» перед выбором профиля.")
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
        self._set_status("параметры связи сохранены", theme.SUCCESS)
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
            self.log("!! Откройте хранилище, выберите ключ и сохраните «Связь»")
            return False
        try:
            current = self.pages["link"].collect()
            # Also catch unsaved RELAY, power, timeout and callsign edits:
            # those are build options, not part of the wire profile in zn-link.
            flags = config_gen.render(self.cfg)
            if config_gen.validate(current) or config_gen.render(current) != flags:
                raise ValueError
        except (TypeError, ValueError, tk.TclError):
            self.log("!! Проверьте и сохраните настройки в «Связь» перед сборкой или проверкой пары")
            return False
        if build:
            try:
                if config_gen.validate(dict(self.cfg, binding_phrase=phrase)):
                    raise ValueError
                self._link_files.write(flags)
            except (OSError, TypeError, ValueError):
                self.log("!! Не удалось записать super_defines. Проверьте «Связь» и доступ к файлу")
                return False
        return True

    def build(self, preset):
        self._start([preset])

    def flash(self, preset, page):
        self._start([preset], page, build=False)

    def build_and_flash(self, preset, page):
        self._start([preset], page)

    def flash_pair(self, page):
        self._start(self.pages["devices"].selected_pair(), page)

    def check_pair(self):
        self._start(self.pages["devices"].selected_pair(), build=False)

    def _start(self, presets, page=None, build=True):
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
                    self.log("!! Не выбран COM-порт для " + preset)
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
            self._set_status("отменено", theme.DANGER)
            return
        self._running = step()
        if not self._running:
            self._queue.clear()
            self._set_status("готов", theme.TEXT_MUTED)
            return
        self._set_status("работаю…", theme.ACCENT)

    def _step_done(self, ok, summary):
        self._running = False
        self.log(("== " if ok else "!! ") + summary)
        if not ok or self._queue_cancelled:
            self._queue.clear()
            self._queue_cancelled = False
            self._set_status("отменено" if ok else "ошибка", theme.DANGER)
            return
        if self._queue:
            self._pump()
        else:
            self._set_status("готов", theme.SUCCESS)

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
