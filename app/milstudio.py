#!/usr/bin/env python3
"""«Зарница» — десктопное приложение для сборки и прошивки пары
RadioMaster TX12 (TX) + SpeedyBee Nano (RX) с функциями AUTO_TUNE,
LOCK_RATE_WHEN_ARMED, DISCONNECT, RELAY, FAILSAFE и TX_POWER.

Запуск из репозитория:  python app/milstudio.py
Сборка .exe:            app\\build_exe.bat
"""

import json
import os
import sys
import tkinter as tk

import customtkinter as ctk

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import theme
import backend
import config_gen
from vault import Vault
from devices import DEVICE_ORDER
from pages import DevicesPage, LinkPage, VaultPage, ProfilesPage, ConsolePage

APP_NAME = "Зарница"
SETTINGS_NAME = "settings.json"
VAULT_NAME = "vault.dat"

NAV = [
    ("devices", "Устройства"),
    ("link", "Связь"),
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
        icon_png = os.path.join(app_dir(), "assets", "icon.png")
        if os.path.isfile(icon_png):
            self.iconphoto(True, tk.PhotoImage(file=icon_png))

        self.repo_root = backend.find_repo_root()
        self.vault = Vault(os.path.join(app_dir(), VAULT_NAME))
        self.cfg = self._load_settings()
        self._queue = []

        self.runner = backend.Runner(
            self.repo_root or os.getcwd(),
            on_line=lambda line: self.after(0, self.log, line),
            on_done=lambda ok, summary: self.after(0, self._step_done, ok, summary))

        self._build_layout()
        self._show("devices")
        if self.repo_root is None:
            self.log("!! Репозиторий с прошивкой не найден рядом с приложением. "
                     "Положите MILStudio рядом с папками firmware/ и flasher/.")
        else:
            self.log("Репозиторий: " + self.repo_root)

    # ---------- каркас окна ----------

    def _build_layout(self):
        self.sidebar = ctk.CTkFrame(self, fg_color=theme.BG_SIDEBAR,
                                    corner_radius=0, width=200)
        self.sidebar.pack(side="left", fill="y")
        self.sidebar.pack_propagate(False)

        logo = ctk.CTkLabel(self.sidebar, text=APP_NAME, font=theme.FONT_TITLE,
                            text_color=theme.ACCENT)
        logo.pack(padx=theme.PAD, pady=(24, 4), anchor="w")
        ctk.CTkLabel(self.sidebar, text="TX12 + SpeedyBee Nano",
                     font=theme.FONT_SMALL,
                     text_color=theme.TEXT_MUTED).pack(padx=theme.PAD, anchor="w")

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
            "vault": VaultPage(self.container, self),
            "profiles": ProfilesPage(self.container, self),
            "console": ConsolePage(self.container, self),
        }

    def _show(self, key):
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
                return json.load(f)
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
        self.pages["link"].refresh_keys()

    # ---------- операции ----------

    def log(self, line):
        self.pages["console"].append(line)

    def apply_profile(self, values):
        self.cfg.update(values)
        self._save_settings()
        self.pages["link"].destroy()
        self.pages["link"] = LinkPage(self.container, self)
        self._show("link")
        self.log("Профиль применён — проверьте параметры и запишите super_defines.txt")

    def save_link_config(self, cfg, error_label):
        errors = config_gen.validate(cfg)
        if errors:
            error_label.configure(text="\n".join(errors))
            return False
        self.cfg.update(cfg)
        self._save_settings()
        try:
            path = config_gen.write(self._repo(), self.cfg)
        except Exception as exc:
            error_label.configure(text=str(exc))
            return False
        self.log("Записан " + path)
        return True

    def _repo(self):
        if self.repo_root is None:
            raise RuntimeError("репозиторий не найден")
        return self.repo_root

    def _ensure_config(self):
        """Перед сборкой перезаписываем super_defines из текущей конфигурации,
        чтобы TX и RX гарантированно получили одинаковые ключ и AUTO_TUNE."""
        if self.repo_root is None:
            self.log("!! Репозиторий не найден — сборка невозможна")
            return False
        if not self.cfg.get("binding_phrase"):
            label = self.cfg.get("binding_label")
            phrase = self.vault_phrase(label) if label else None
            if phrase:
                self.cfg["binding_phrase"] = phrase
        errors = config_gen.validate(self.cfg)
        if errors:
            self.log("!! Конфигурация не записана:")
            for err in errors:
                self.log("   " + err)
            self.log("   Откройте вкладку «Связь», выберите ключ и запишите super_defines")
            return False
        config_gen.write(self.repo_root, self.cfg)
        return True

    def build(self, preset):
        if self._ensure_config():
            self._enqueue([lambda p=preset: self.runner.build(p)])

    def flash(self, preset, page):
        steps = self._flash_steps(preset, page)
        if steps:
            self._enqueue(steps)

    def build_and_flash(self, preset, page):
        if not self._ensure_config():
            return
        steps = [lambda p=preset: self.runner.build(p)]
        steps += self._flash_steps(preset, page)
        if len(steps) > 1:
            self._enqueue(steps)

    def flash_pair(self, page):
        if not self._ensure_config():
            return
        steps = []
        for preset in DEVICE_ORDER:
            steps.append(lambda p=preset: self.runner.build(p))
            steps += self._flash_steps(preset, page)
        self._enqueue(steps)

    def _flash_steps(self, preset, page):
        if page.use_wifi(preset):
            return [lambda p=preset, pg=page:
                    self.runner.flash_wifi(p, pg.address(p))]
        port = page.selected_port(preset)
        if not port:
            self.log("!! Не выбран COM-порт для " + preset)
            return []
        return [lambda p=preset, pt=port, e=page.erase(preset):
                self.runner.flash_uart(p, pt, e)]

    def _enqueue(self, steps):
        self._queue.extend(steps)
        self._pump()

    def _pump(self):
        if self.runner.busy or not self._queue:
            return
        step = self._queue.pop(0)
        if step() is False:
            self._queue.clear()
            self._set_status("готов", theme.TEXT_MUTED)
            return
        self._set_status("работаю…", theme.ACCENT)

    def _step_done(self, ok, summary):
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
        self.runner.cancel()
        self.destroy()


def main():
    app = MilStudio()
    app.protocol("WM_DELETE_WINDOW", app.on_closing)
    app.mainloop()


if __name__ == "__main__":
    main()
