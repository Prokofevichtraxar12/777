#!/usr/bin/env python3
"""«Зарница» — десктопное приложение для сборки и прошивки пары
RadioMaster TX12 или BETAFPV Micro 1W (TX) + SpeedyBee или BETAFPV Nano (RX) с функциями AUTO_TUNE,
LOCK_RATE_WHEN_ARMED, DISCONNECT, RELAY, FAILSAFE и TX_POWER.

Запуск из репозитория:  python app/milstudio.py
Иконки для .exe:        python app/icon_gen.py
"""

import json
import os
import sys
import time
import tkinter as tk

import customtkinter as ctk
from PIL import Image, ImageTk

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import theme
import backend
import config_gen
import icon_gen
from diagnostics import BlackBox, radio_settings, twin
from bench_page import BenchPage
from vault import Vault
from pages import DevicesPage, LinkPage, VaultPage, ProfilesPage, ConsolePage

APP_NAME = "Зарница"
SETTINGS_NAME = "settings.json"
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
        ctk.set_appearance_mode("dark")
        self.title(APP_NAME)
        self.geometry("980x720")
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
            self.emblem = ctk.CTkImage(light_image=mark, size=(96, 96))

        self.repo_root = backend.find_repo_root()
        self.vault = Vault(os.path.join(app_dir(), VAULT_NAME))
        self.cfg = self._load_settings()
        self.blackbox = BlackBox(app_dir())
        self._queue = []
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

    # ---------- каркас окна ----------

    def _build_layout(self):
        self.sidebar = ctk.CTkFrame(self, fg_color=theme.BG_SIDEBAR,
                                    corner_radius=0, width=200)
        self.sidebar.pack(side="left", fill="y")
        self.sidebar.pack_propagate(False)

        logo = ctk.CTkLabel(self.sidebar, text=APP_NAME.upper(), font=theme.FONT_TITLE,
                            image=self.emblem, compound="top", text_color=theme.TEXT)
        logo.pack(padx=theme.PAD, pady=(20, 4))
        ctk.CTkLabel(self.sidebar, text="TX12 / BETAFPV Micro 1W\nNano: SpeedyBee / BETAFPV",
                     font=theme.FONT_SMALL,
                     text_color=theme.TEXT_MUTED).pack(padx=theme.PAD, pady=(0, 16))

        self.nav_buttons = {}
        for key, label in NAV:
            btn = ctk.CTkButton(self.sidebar, text=label, anchor="w",
                                command=lambda k=key: self._show(k),
                                fg_color="transparent", text_color=theme.TEXT,
                                hover_color=theme.BG_CARD_HOVER,
                                font=theme.FONT_H2, height=42, corner_radius=8)
            btn.pack(fill="x", padx=10, pady=2)
            self.nav_buttons[key] = btn

        self.status = ctk.CTkLabel(self.sidebar, text="", font=theme.FONT_SMALL,
                                   text_color=theme.TEXT_MUTED, justify="left",
                                   wraplength=170)
        self.status.pack(side="bottom", padx=theme.PAD, pady=theme.PAD, anchor="w")
        self._set_status("готов", theme.TEXT_MUTED)

        self.container = ctk.CTkFrame(self, fg_color=theme.BG_APP, corner_radius=0)
        self.container.pack(side="left", fill="both", expand=True,
                            padx=theme.PAD, pady=theme.PAD)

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
        for name, page in self.pages.items():
            if name == key:
                page.place(relx=0, rely=0, relwidth=1, relheight=1)
            else:
                page.place_forget()
        for name, btn in self.nav_buttons.items():
            btn.configure(fg_color=theme.BG_CARD if name == key else "transparent",
                          text_color=theme.ACCENT if name == key else theme.TEXT)

    def _set_status(self, text, color):
        self.status.configure(text="● " + text, text_color=color)

    # ---------- настройки ----------

    def _settings_path(self):
        return os.path.join(app_dir(), SETTINGS_NAME)

    def _load_settings(self):
        try:
            with open(self._settings_path(), encoding="utf-8") as f:
                settings = json.load(f)
                settings.pop("binding_phrase", None)
                return settings
        except Exception:
            return {}

    def _save_settings(self):
        public = {k: v for k, v in self.cfg.items() if k != "binding_phrase"}
        try:
            with open(self._settings_path(), "w", encoding="utf-8") as f:
                json.dump(public, f, ensure_ascii=False, indent=2)
        except Exception as exc:
            self.log("!! Не удалось сохранить настройки: %s" % exc)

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
            self._queue.clear()
            self.log("Хранилище закрыто: ожидающие операции отменены.")
        self.pages["link"].refresh_keys()
        self.pages["vault"].refresh()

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

    def on_vault_opened(self):
        self._activity()
        self.pages["link"].refresh_keys()

    # ---------- операции ----------

    def log(self, line):
        self.pages["console"].append(line)

    def apply_profile(self, values):
        if self._running or self._queue:
            self.log("!! Дождитесь завершения текущей операции")
            return
        self.cfg.update(values)
        self._save_settings()
        self.pages["link"].destroy()
        self.pages["link"] = LinkPage(self.container, self)
        self._show("link")
        self.log("Профиль применён — проверьте параметры и запишите super_defines.txt")

    def save_link_config(self, cfg, error_label):
        if self._running:
            error_label.configure(text="Дождитесь завершения текущей операции")
            return False
        errors = config_gen.validate(cfg)
        if errors:
            error_label.configure(text="\n".join(errors))
            return False
        try:
            path = config_gen.write(self._repo(), cfg)
        except Exception as exc:
            error_label.configure(text=str(exc))
            return False
        self.cfg.update({k: v for k, v in cfg.items() if k != "binding_phrase"})
        self._save_settings()
        self.log("Записан " + path)
        return True

    def _repo(self):
        if self.repo_root is None:
            raise RuntimeError("репозиторий не найден")
        return self.repo_root

    def _ensure_config(self, build=True):
        if self.repo_root is None:
            self.log("!! Репозиторий не найден")
            return False
        if self._running or self.runner.busy or self._queue or self.pages["bench"].active:
            self.log("!! Дождитесь завершения текущей операции")
            return False
        label = self.cfg.get("binding_label")
        phrase = self.vault_phrase(label)
        if not phrase or self.pages["link"].key_var.get() != label:
            self.log("!! Откройте хранилище, выберите ключ и сохраните «Связь»")
            return False
        try:
            current = self.pages["link"].collect()
            if config_gen.validate(current) or radio_settings(current) != radio_settings(self.cfg):
                raise ValueError
        except (TypeError, ValueError, tk.TclError):
            self.log("!! Проверьте и сохраните настройки в «Связь» перед сборкой или проверкой пары")
            return False
        if build:
            try:
                config_gen.write(self.repo_root, dict(self.cfg, binding_phrase=phrase))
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
        self._start(page.selected_pair(), page)

    def check_pair(self):
        self._start(self.pages["devices"].selected_pair(), build=False)

    def _start(self, presets, page=None, build=True):
        if not self._ensure_config(build):
            return
        label = self.cfg["binding_label"]
        revision = self.vault.revision
        if len(presets) == 2:
            try:
                settings = radio_settings(self.cfg)
                if any(not 0 <= n <= 65535 for n in settings):
                    raise ValueError("Проверьте сохранённые настройки частот.")
                for hz in config_gen.RATES:
                    for mode in ("Wide", "Hybrid"):
                        for ratio in (2, 4, 8, 16):
                            twin(presets, self.cfg, hz=hz, mode=mode, ratio=ratio)
                self.log("Модель пары: 7–44 Гц, CH1–12, Wide и Hybrid, 1:2–1:16 — проверено")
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
                    bytes.fromhex(config_gen.binding_id(self.vault_phrase(label)))))
        # Finish BOTH builds and authenticate both images before either write.
        # A failed second build must not leave the first module updated.
        if len(presets) == 2:
            tx, rx = presets
            steps.append(lambda: self.runner.verify_pair(
                tx, rx, self.vault.firmware_key(label, tx) + self.vault.firmware_key(label, rx),
                settings))
        for preset in presets if page is not None else ():
            if page.use_wifi(preset):
                steps.append(lambda p=preset, ip=page.address(preset):
                             self.runner.flash_wifi(p, self.vault.firmware_key(label, p), ip))
            else:
                port = page.selected_port(preset)
                if not port:
                    self.log("!! Не выбран COM-порт для " + preset)
                    return
                steps.append(lambda p=preset, pt=port, erase=page.erase(preset):
                             self.runner.flash_uart(p, self.vault.firmware_key(label, p), pt, erase))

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
        if not ok:
            self._queue.clear()
            self._set_status("ошибка", theme.DANGER)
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
