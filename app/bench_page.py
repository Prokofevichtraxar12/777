"""Read-only pair diagnostics for the desktop flasher."""

import json
from pathlib import Path
import time
from tkinter import filedialog

import customtkinter as ctk
import serial

import backend
import theme
from bench_msp import Reader
from config_gen import RATES, switch_assignments
from devices import DEVICES
from diagnostics import Passport, POSITIONS, twin
from pages import accent_button, card, ghost_button, h1, muted

CHANNELS = ["Крен", "Тангаж", "Рыскание", "Газ"] + [f"CH{i}" for i in range(5, 13)]


class BenchPage(ctk.CTkScrollableFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        self.timer = self.reader = self.run = self.report = None
        self.active = False
        self.demo = False
        model = card(self)
        model.pack(fill="x", pady=(0, 12))
        self.title = h1(model, "Цифровой двойник")
        self.title.pack(anchor="w", padx=16, pady=(12, 2))
        muted(model, "Модель слотов · параметры для расчёта, не команды пульту").pack(anchor="w", padx=16)
        row = self._row(model)
        self.selectors = []
        for values in ([f"{hz} Гц" for hz in RATES], ["Wide", "Hybrid"],
                       ["1:4", "1:2", "1:8", "1:16"], ["CH7", "CH6", "CH8", "CH9", "CH10", "CH11", "CH12"]):
            box = ctk.CTkOptionMenu(row, values=values, width=101, fg_color=theme.BG_INPUT,
                                    text_color=theme.TEXT, button_color=theme.ACCENT_DIM, command=self.refresh)
            box.pack(side="left", padx=(0, 6))
            self.selectors.append(box)
        ghost_button(row, "Проверить .znfw", self._verify, width=140).pack(side="right")
        self.summary = self._note(model)

        panel = card(self)
        panel.pack(fill="x", pady=(0, 12))
        h1(panel, "Паспорт пары  /  MSP по USB").pack(anchor="w", padx=16, pady=(12, 2))
        muted(panel, "Без винтов. Газ внизу, ARM выключен. Выберите свободный трёхпозиционный AUX "
                     "без функций ARM, режимов и исполнительных устройств. Только чтение MSP.",
              justify="left", wraplength=580).pack(anchor="w", padx=16)
        row = self._row(panel)
        self.port = ctk.CTkComboBox(row, width=135, values=[], fg_color=theme.BG_INPUT,
                                    border_color=theme.BORDER)
        self.port.pack(side="left")
        ghost_button(row, "Порты", self._ports, width=70).pack(side="left", padx=6)
        accent_button(row, "Начать USB", self.start_usb, width=110).pack(side="left")
        ghost_button(row, "Стоп", self.stop, width=70).pack(side="left", padx=6)
        ghost_button(row, "Демо", self.start_demo, width=78).pack(side="right")
        self.message = self._note(panel)
        self.message.configure(text="Выберите порт контроллера или запустите демо без плат.")
        self.channels = []
        grid = self._row(panel)
        for i in range(12):
            grid.grid_columnconfigure(i % 4, weight=1, uniform="ch")
            field = ctk.CTkLabel(grid, text=f"{CHANNELS[i]}  —", fg_color=theme.BG_INPUT,
                                 text_color=theme.TEXT, font=theme.FONT_BODY, corner_radius=6)
            field.grid(row=i // 4, column=i % 4, padx=2, pady=2, sticky="ew")
            self.channels.append(field)
        muted(panel, "мкс · ниже — время с изменения ≥20 мкс (— нет изменения). "
                     "Возраст принятых команд смотрите на RX → RC age (ms).",
              wraplength=580, justify="left").pack(anchor="w", padx=16, pady=(0, 8))
        box = card(self)
        box.pack(fill="x")
        row = self._row(box)
        h1(row, "Чёрный ящик").pack(side="left")
        ghost_button(row, "Повторить", self.replay, width=105).pack(side="left", padx=12)
        ghost_button(row, "Сохранить паспорт", self.export, width=160).pack(side="right")
        self.history = self._note(box)

    def _row(self, parent):
        row = ctk.CTkFrame(parent, fg_color="transparent")
        row.pack(fill="x", padx=16, pady=9)
        return row

    def _note(self, parent):
        label = ctk.CTkLabel(parent, text="", text_color=theme.TEXT, wraplength=580,
                             justify="left", font=theme.FONT_BODY)
        label.pack(anchor="w", padx=16, pady=(0, 10))
        return label

    def _ports(self):
        if self.active:
            return
        ports = backend.list_ports()
        self.port.configure(values=ports)
        if self.port.get() not in ports:
            self.port.set(ports[0] if ports else "")

    def refresh(self, _value=None):
        pair = self.app.pages["devices"].selected_pair()
        if not self.active and self.run and (pair != self.context["pair"] or _value is not None):
            self.run = self.report = None
            self.message.configure(text="Выбор изменился. Запустите новый тест.", text_color=theme.TEXT_MUTED)
            for i, field in enumerate(self.channels):
                field.configure(text=f"{CHANNELS[i]}  —", text_color=theme.TEXT)
        self.title.configure(text="  →  ".join(DEVICES[name]["name"] for name in pair)
                             if all(pair) else "Цифровой двойник")
        if _value is None:
            self._ports()
            self.replay()
        rate, mode, ratio, aux = [box.get() for box in self.selectors]
        try:
            p = twin(pair, self.app.cfg, int(rate.split()[0]), mode, int(ratio[2:]), int(aux[2:]))
        except (ValueError, TypeError) as exc:
            self.summary.configure(text=str(exc), text_color=theme.DANGER)
            return None
        note = " FAST_SWITCH: верхняя оценка при непрерывном движении AUX." if p["priority"] else ""
        self.summary.configure(text=(
            f"SF{p['sf']} · в сценарии: RC до {p['rc_ms']} мс, {aux} до {p['aux_ms']} мс, "
            f"с одной потерей — {p['loss_ms']} мс.\n"
            f"Сбор CH1–12 после паузы: до {p['reacquire_ms']} мс после синхронизации. "
            "Это расчёт, не измерение связи." + note), text_color=theme.TEXT)
        return p

    def _verify(self):
        if self.active:
            return
        self.app.check_pair()
        self.app._show("console")

    def replay(self):
        try:
            cases = self.app.blackbox.replay()
            last = ""
            if cases:
                ch, _, _, other, _ = cases[-1]
                last = f" Последний: CH{ch} → CH{other}." if other else f" Последний: таймаут CH{ch}."
            self.history.configure(text=f"Повторено ошибок диагностики: {len(cases)}.{last} "
                                   "Для проверки исправления повторите тест USB.", text_color=theme.TEXT_MUTED)
        except (OSError, ValueError, RecursionError):
            self.history.configure(text="Невозможно прочитать или повторить bench-cases.json.",
                                   text_color=theme.DANGER)

    def start_usb(self):
        self._begin(False)

    def start_demo(self):
        self._begin(True)

    def _begin(self, demo):
        if self.active:
            return
        if self.app._running or self.app.runner.busy or self.app._queue:
            self.message.configure(text="Дождитесь завершения операции.", text_color=theme.WARNING)
            return
        model = self.refresh("start")
        if not model:
            return
        if not demo:
            if self.app.settings_error:
                self.message.configure(text="Восстановите settings.json до проверки USB.",
                                       text_color=theme.DANGER)
                return
            try:
                assigned = switch_assignments(self.app.cfg).get(model["channel"])
            except (ValueError, TypeError):
                self.message.configure(text="Проверьте назначения в «Связь».", text_color=theme.DANGER)
                return
            if assigned:
                self.message.configure(text=f"CH{model['channel']} занят: {', '.join(assigned)}. "
                                       "Для USB-теста выберите свободный AUX.", text_color=theme.DANGER)
                return
        self.report = None
        self.demo = demo
        self.run = Passport(model["channel"])
        self.context = dict(source="demo" if demo else "MSP", model=model,
                            pair=self.app.pages["devices"].selected_pair())
        for i, field in enumerate(self.channels):
            field.configure(text=f"{CHANNELS[i]}  —")
        if not demo:
            port = self.port.get().strip()
            if not port or port not in backend.list_ports():
                self.message.configure(text="Выберите USB-порт контроллера.", text_color=theme.WARNING)
                return
            try:
                self.reader = Reader(serial.Serial(port, 115200, timeout=0, write_timeout=0.1))
            except (OSError, ValueError):
                self.message.configure(text="Не удалось открыть порт.", text_color=theme.DANGER)
                return
        self.active = True
        for selector in [*self.selectors, self.port]:
            selector.configure(state="disabled")
        self.message.configure(text="Чтение состояния контроллера…", text_color=theme.ACCENT)
        self._tick()

    def _tick(self):
        self.timer = None
        now = time.monotonic_ns() // 1000000
        run = self.run
        try:
            if self.demo:
                values = [1500, 1500, 1500, 1000, 1000] + [1000] * 7
                if run.values:
                    target = run.target if now - run.started >= 750 else (run.target - 1) % 3
                    values[run.channel - 1] = 1000 + 500 * target
            else:
                values = self.reader.poll(now)
            if values is not None:
                run.observe(now, values)
                for i, field in enumerate(self.channels):
                    age = "—" if run.changed[i] is None else f"{now - run.changed[i]} мс"
                    field.configure(text=f"{CHANNELS[i]}  {run.values[i]} мкс\n{age}",
                                    text_color=theme.ACCENT if i + 1 == run.channel else theme.TEXT)
                if run.result != "waiting":
                    self._finish()
                    return
                self.message.configure(text=("ДЕМО · " if self.demo else "USB · ") +
                                       f"Шаг {len(run.steps)+1}/3 · CH{run.channel} → "
                                       f"{POSITIONS[run.target]} · удерживайте 0,2 с")
        except (OSError, ValueError) as exc:
            self.stop()
            self.message.configure(text=str(exc) if isinstance(exc, ValueError) else "Порт недоступен.",
                                   text_color=theme.DANGER)
            return
        self.timer = self.after(50 if self.demo else 15, self._tick)

    def _finish(self):
        run = self.run
        self.stop()
        self.report = dict(self.context, result=run.result, steps=run.steps, incident=run.incident)
        text = "3/3 положения подтверждены. Проверен только выбранный AUX."
        if run.incident:
            other = run.incident[3]
            text = f"Обнаружено движение CH{other}. Проверьте назначение AUX." if other else "Нет подтверждения за 15 с."
            if not self.demo:
                try:
                    self.app.blackbox.record(run.incident)
                    self.replay()
                except (OSError, ValueError, RecursionError):
                    text += " Не удалось записать журнал."
        self.message.configure(text=("ДЕМО · " if self.demo else "USB · ") + f"CH{run.channel}: " + text,
                               text_color=theme.DANGER if run.incident else theme.SUCCESS)

    def stop(self):
        if not self.active:
            return
        self.active = False
        if self.timer is not None:
            self.after_cancel(self.timer)
            self.timer = None
        if self.reader:
            self.reader.port.close()
            self.reader = None
        for selector in [*self.selectors, self.port]:
            selector.configure(state="normal")
        self.message.configure(text="Тест остановлен. Данные не обновляются.", text_color=theme.TEXT_MUTED)

    def export(self):
        if not self.report:
            self.history.configure(text="Сначала завершите тест USB или демо.", text_color=theme.WARNING)
            return
        path = filedialog.asksaveasfilename(defaultextension=".json", initialfile="passport.json",
                                            filetypes=[("JSON", "*.json")], confirmoverwrite=False)
        if path:
            destination = Path(path)
            if (destination.suffix.lower() != ".json"
                    or destination.name.lower() in ("settings.json", self.app.blackbox.path.name)):
                self.history.configure(text="Выберите новое имя паспорта с расширением .json.",
                                       text_color=theme.WARNING)
                return
            try:
                with destination.open("x", encoding="utf-8") as output:
                    json.dump(self.report, output, ensure_ascii=False, indent=2)
                self.history.configure(text="Паспорт сохранён.", text_color=theme.SUCCESS)
            except FileExistsError:
                self.history.configure(text="Файл уже существует. Выберите новое имя паспорта.",
                                       text_color=theme.WARNING)
            except OSError:
                self.history.configure(text="Не удалось записать паспорт.", text_color=theme.DANGER)
