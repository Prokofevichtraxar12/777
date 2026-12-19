"""Read-only pair diagnostics for the desktop flasher."""

import json
from pathlib import Path
import time
from tkinter import StringVar, filedialog

import customtkinter as ctk
import serial

import backend
import theme
from bench_msp import Reader
from config_gen import RATES, switch_assignments
from controls import accent_button, card, combo, ghost_button, h1, muted, option, wrap
from devices import DEVICES
from diagnostics import Passport, POSITIONS, position, twin
from motion import Shimmer
from verify import LIMITS, analyze, describe, positions

CHANNELS = ["Крен", "Тангаж", "Рыскание", "Газ"] + [f"CH{i}" for i in range(5, 13)]


class BenchPage(ctk.CTkScrollableFrame):
    def __init__(self, master, app):
        super().__init__(master, fg_color=theme.BG_APP, corner_radius=0)
        self.app = app
        self.timer = self.reader = self.run = self.report = None
        self.active = False
        self.demo = False
        model = card(self)
        model.pack(fill="x", pady=(0, 15))
        top = self._row(model)
        ghost_button(top, "Проверить .znfw", self._verify, image=theme.icon("check", 17),
                     width=178).pack(side="right")
        self.title = wrap(h1(top, "Цифровой двойник", "scope"))
        self.title.pack(side="left", fill="x", expand=True)
        row = self._row(model)
        self.selectors = []
        options = (("Частота слотов", [f"{hz} Гц" for hz in RATES]),
                   ("Режим каналов", ["Wide", "Hybrid"]),
                   ("Телеметрия", ["Std", "1:2", "1:4", "1:8", "1:16"]),
                   ("Канал AUX", ["CH7", "CH6", "CH8", "CH9", "CH10", "CH11", "CH12"]))
        for i, (caption, values) in enumerate(options):
            row.grid_columnconfigure(i, weight=1, uniform="selector")
            muted(row, caption).grid(row=0, column=i, sticky="w", pady=(0, 4))
            box = option(row, values=values, command=self.refresh, dynamic_resizing=False)
            box.grid(row=1, column=i, sticky="ew", padx=(0, 10 if i < 3 else 0))
            self.selectors.append(box)
        self.summary = self._note(model)

        panel = card(self)
        panel.pack(fill="x", pady=(0, 15))
        top = self._row(panel)
        h1(top, "Проверка полётного контроллера по USB · VERIFY", "wave").pack(side="left")
        self.demo_button = ghost_button(top, "Демо", self.start_demo, image=theme.icon("play", 16), width=108)
        self.demo_button.pack(side="right")
        wrap(muted(panel, "Снимите винты и отключите исполнительные устройства. Газ внизу, ARM выключен. "
                   "MSP используется только для чтения. Во время сбора данных не двигайте переключатели. "
                   "Для теста выберите свободный AUX и проверьте миксы. Не меняйте модель TX.",
                   wraplength=720)).pack(fill="x", padx=16, pady=(0, 5))
        row = self._row(panel)
        self.port_var = StringVar(master=self)
        self.port = combo(row, width=175, variable=self.port_var, placeholder="Порт контроллера")
        self.port_var.trace_add("write", self._port_changed)
        self.port.pack(side="left")
        self.refresh_button = ghost_button(row, "Порты", self._ports, image=theme.icon("refresh", 16), width=103)
        self.refresh_button.pack(side="left", padx=(8, 14))
        self.scan_button = accent_button(row, "Снять данные", self.scan_usb, width=149, height=40)
        self.scan_button.pack(side="left")
        self.aux_button = ghost_button(row, "Тест AUX", self.start_usb, width=111)
        self.aux_button.pack(side="left", padx=8)
        self.stop_button = ghost_button(row, "Стоп", self.stop, image=theme.icon("stop", 15),
                                        width=98, state="disabled")
        self.stop_button.pack(side="right")
        activity = ctk.CTkFrame(panel, fg_color=theme.BG_INPUT, corner_radius=10)
        activity.pack(fill="x", padx=16, pady=(4, 5))
        self.message = wrap(ctk.CTkLabel(activity, text="", text_color=theme.TEXT_MUTED,
                                         font=theme.FONT_H2, height=24))
        self.message.pack(fill="x", padx=14, pady=9)
        self.message.configure(text="Выберите порт контроллера или запустите демо без плат.")
        self.progress = Shimmer(activity, theme.BG_INPUT, height=10)
        self.evidence = self._note(panel)
        self.evidence.pack_forget()
        self.channels = []
        grid = self._row(panel)
        self._channel_grid = grid
        for i in range(12):
            grid.grid_columnconfigure(i % 4, weight=1, uniform="ch")
            field = ctk.CTkLabel(grid, text=f"{CHANNELS[i]}  —", fg_color=theme.BG_INPUT,
                                 text_color=theme.TEXT, height=46, font=theme.FONT_SMALL, corner_radius=8)
            field.grid(row=i // 4, column=i % 4, padx=3, pady=3, sticky="ew")
            self.channels.append(field)
        self.stats = self._note(panel)
        self.stats.configure(text="Каналы · ожидание данных", text_color=theme.TEXT_MUTED)
        wrap(muted(panel, "Под значением — минимум и максимум в мкс и время с последнего изменения на 20 мкс и более. "
                   "Паузы опроса MSP не означают потерю пакетов. Возраст команд: RX → RC age (ms). " + LIMITS,
                   wraplength=720)).pack(fill="x", padx=16, pady=(0, 16))
        box = card(self)
        box.pack(fill="x")
        row = self._row(box)
        h1(row, "Чёрный ящик", "folder").pack(side="left")
        ghost_button(row, "Повторить", self.replay, width=112).pack(side="left", padx=12)
        ghost_button(row, "Сохранить паспорт", self.export, width=175).pack(side="right")
        self.history = self._note(box)
        ghost_button(box, "Журналы SELF-SCAN / BLACKBOX", self._lab, width=301,
                     image=theme.icon("scope", 21)).pack(anchor="w", padx=16, pady=(0, 16))

    def _lab(self):
        from radio_lab import open_lab
        open_lab(self)

    def _row(self, parent):
        row = ctk.CTkFrame(parent, fg_color="transparent")
        row.pack(fill="x", padx=16, pady=9)
        return row

    def _note(self, parent):
        label = wrap(ctk.CTkLabel(parent, text="", text_color=theme.TEXT, wraplength=720,
                                  height=22, font=theme.FONT_BODY), 1280)
        label.pack(fill="x", padx=16, pady=(3, 12))
        return label

    def _ports(self):
        if self.active:
            return
        ports = backend.list_ports()
        self.port.configure(values=ports)
        if self.port_var.get() not in ports:
            self.port_var.set(ports[0] if ports else "")

    def _port_changed(self, *_):
        # The editable combo clears then inserts, even on reselecting the
        # same port. Check a blank value once Tk has finished the edit.
        if self.run and not self.port_var.get():
            self.after_idle(self._check_selection)
        else:
            self._check_selection()

    def _selection(self):
        # In-memory guard only. Never put the settings or key label in a report.
        return (self.app.pages["devices"].selected_pair(), self.app.settings_error,
                {k: v for k, v in self.app.cfg.items() if k != "binding_phrase"},
                tuple(box.get() for box in self.selectors), id(self.app.pages["link"]),
                self.port_var.get().strip())

    def _check_selection(self, *, restart=False):
        if self.run and (restart or self.selection != self._selection()):
            self._invalidate()

    def _invalidate(self):
        self.stop()
        if self.report and not self.app.operation_pending:
            self.app._set_status("Результат стенда сброшен", theme.TEXT_MUTED)
        self.run = self.report = self.audit = None
        self.evidence.configure(text="")
        self.evidence.pack_forget()
        self.stats.configure(text="")
        self.message.configure(text="Порт, модель или профиль изменились. Повторите VERIFY.",
                               text_color=theme.WARNING)
        for i, field in enumerate(self.channels):
            field.configure(text=f"{CHANNELS[i]}  —", text_color=theme.TEXT, fg_color=theme.BG_INPUT)

    def refresh(self, _value=None):
        pair = self.app.pages["devices"].selected_pair()
        if _value is None:
            self._ports()
            self.replay()
        self._check_selection(restart=_value == "start")
        name = "  →  ".join(DEVICES[key]["name"] for key in pair) if all(pair) else "Цифровой двойник"
        self.title.configure(text="  " + name)
        rate, mode, ratio, aux = [box.get() for box in self.selectors]
        alternative = "SNAPSHOT" if self.app.cfg.get("snapshot") else "Hybrid"
        self.selectors[1].configure(values=["Wide", alternative])
        if mode in ("Hybrid", "SNAPSHOT"):
            self.selectors[1].set(alternative)
            mode = "Hybrid"
        try:
            denom = None if ratio == "Std" else int(ratio[2:])
            p = twin(pair, self.app.cfg, int(rate.split()[0]), mode, denom, int(aux[2:]))
        except (ValueError, TypeError) as exc:
            self.summary.configure(text=str(exc), text_color=theme.DANGER)
            return None
        note = " FAST_SWITCH: верхняя оценка при непрерывном движении AUX." if p["priority"] else ""
        if p.get("snapshot"):
            mode = "SNAPSHOT"
            note += " CH9 — двухпозиционный, остальные CH6–12 — трёхпозиционные."
        loss = ""
        warning = False
        if "rc_loss_ms" in p and "margin_ms" in p:
            warning = p["margin_ms"] < 0
            interval = str(p["rc_loss_ms"]).removesuffix(".0").replace(".", ",")
            margin = f"{p['margin_ms']:+}".removesuffix(".0").replace(".", ",")
            loss = (f"При потере одной команды RC — {interval} мс. Запас до порога "
                    f"FC 2026.12.2 (150 мс): {margin} мс"
                    + (" · порог превышен. " if warning else ". "))
        self.summary.configure(text=(
            f"{mode} · SF{p['sf']} · TLM 1:{p['ratio']} · RC до {p['rc_ms']} мс · {aux} до {p['aux_ms']} мс "
            f"(с одной потерей AUX — {p['loss_ms']} мс).\n{loss}"
            f"Сбор CH1–12 после синхронизации: до {p['reacquire_ms']} мс. "
            "Это расчёт, не измерение и не команда пульту." + note),
            text_color=theme.WARNING if warning else theme.TEXT)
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
                ch, _, _, other, _ = cases[-1][:5]
                last = f" Последний: CH{ch} → CH{other}." if other else f" Последний: таймаут CH{ch}."
            text = (f"Повторено сценариев: {len(cases)}.{last} Для проверки исправления повторите тест по USB."
                    if cases else "Сохранённых ошибок диагностики пока нет.")
            self.history.configure(text=text, text_color=theme.TEXT_MUTED)
        except (OSError, ValueError, RecursionError):
            self.history.configure(text="Невозможно прочитать или повторить bench-cases.json.",
                                   text_color=theme.DANGER)

    def start_usb(self):
        self._begin(False)

    def scan_usb(self):
        self._begin(False, monitor=True)

    def start_demo(self):
        self._begin(True)

    def _reveal_demo(self):
        # On smaller displays keep Stop, the current step and the channel
        # readings together. Never scroll a live USB prompt automatically.
        if not self.active or not self.demo or not self.winfo_viewable():
            return
        panel = self._channel_grid.master
        canvas = self._parent_canvas
        top = panel.winfo_y()
        bottom = top + self._channel_grid.winfo_y() + self._channel_grid.winfo_height() + 16
        height = self.winfo_height()
        if bottom > canvas.yview()[1] * height:
            self.app.motion.scroll(canvas, position=min(top, bottom - canvas.winfo_height()) / height)

    def _activity(self, active):
        state = "disabled" if active else "normal"
        for control in (*self.selectors, self.port, self.refresh_button, self.scan_button,
                        self.aux_button, self.demo_button):
            control.configure(state=state)
        self.stop_button.configure(state="normal" if active else "disabled")
        if active:
            self.progress.pack(fill="x", padx=14, pady=(0, 11))
            self.progress.set(1, self.run.positions if self.demo else 1)
            self.app._set_status("Стенд · демонстрация без плат" if self.demo else "Стенд · чтение по USB",
                                 theme.ACCENT)
        else:
            self.progress.set()
            self.progress.pack_forget()
            self.app._set_status("Опрос остановлен", theme.TEXT_MUTED)

    def _begin(self, demo, monitor=False):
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
                self.message.configure(text="Проверьте назначения на вкладке «Связь».", text_color=theme.DANGER)
                return
            if assigned and not monitor:
                self.message.configure(text=f"CH{model['channel']} занят: {', '.join(assigned)}. "
                                       "Для USB-теста выберите свободный AUX.", text_color=theme.DANGER)
                return
        self.report = self.audit = None
        self.demo, self.monitor = demo, monitor
        self.run = Passport(model["channel"], positions(model))
        self.selection = self._selection()
        self.context = dict(source="demo" if demo else "MSP", model=model,
                            pair=self.selection[0], positions=self.run.positions,
                            check="statistics" if monitor else "aux")
        if not demo:
            port = self.port_var.get().strip()
            if not port or port not in backend.list_ports():
                self.message.configure(text="Выберите USB-порт контроллера.", text_color=theme.WARNING)
                return
            try:
                self.reader = Reader(serial.Serial(port, 115200, timeout=0, write_timeout=0.1))
            except (OSError, ValueError):
                self.message.configure(text="Не удалось открыть порт.", text_color=theme.DANGER)
                return
        self.active = True
        self._activity(True)
        for i, field in enumerate(self.channels):
            field.configure(text=f"{CHANNELS[i]}  —",
                            fg_color=theme.ACCENT_DIM if i + 1 == self.run.channel else theme.BG_INPUT,
                            text_color=theme.ACCENT_HOVER if i + 1 == self.run.channel else theme.TEXT)
        self.message.configure(text="Чтение состояния контроллера и назначений. Не двигайте переключатели.",
                               text_color=theme.ACCENT_HOVER)
        self._tick()
        if demo:
            self.after_idle(self._reveal_demo)

    def _tick(self):
        self.timer = None
        if self._selection() != self.selection:
            self._invalidate()
            return
        now = time.monotonic_ns() // 1000000
        run = self.run
        try:
            if self.demo:
                values = [1500, 1500, 1500, 1000, 1000] + [1000] * 7
                if run.values:
                    values[run.channel - 1] = (1000 + 500 * run.target if now - run.started >= 750
                                                else run.values[run.channel - 1])
            else:
                values = self.reader.poll(now)
                # Count time spent in USB I/O before accepting the sample.
                now = time.monotonic_ns() // 1000000
                self.reader.check_deadline(now)
            if values is not None:
                self._sample(now, values)
        except (OSError, ValueError) as exc:
            self.stop()
            self.evidence.configure(text="")
            self.evidence.pack_forget()
            reason = str(exc) if isinstance(exc, ValueError) else "Порт недоступен."
            self.message.configure(text=f"Проверка не завершена. {reason}",
                                   text_color=theme.DANGER)
            return
        if self.active:
            self.timer = self.after(50 if self.demo else 15, self._tick)

    def _sample(self, now, values):
        run = self.run
        awaiting_audit = not self.demo and self.audit is None
        after_inventory = awaiting_audit and run.samples == 2
        if after_inventory and self.monitor:
            # The first two RC samples guard the scan. Start measuring on
            # the first fresh RC afterwards, keeping the AUX test baseline intact.
            self.run = run = Passport(run.channel, run.positions)
        # Two recognized positions can be just 200 µs apart. Don't let a
        # transition during inventory start a hold before the first prompt.
        if awaiting_audit and not self.monitor and run.values:
            index = run.channel - 1
            initial, current = run.baseline[index], values[index]
            if abs(current - initial) >= 250 or position(current) != position(initial):
                raise ValueError("AUX изменился до начала теста. Проверьте модель TX.")
        run.observe(now, values, monitor=self.monitor)
        for i, field in enumerate(self.channels):
            age = "—" if run.changed[i] is None else f"{now - run.changed[i]} мс"
            field.configure(text=f"{CHANNELS[i]}  {run.values[i]} мкс\n"
                                 f"{run.minimum[i]}…{run.maximum[i]} · {age}")
        self.stats.configure(text=f"{'ДЕМО' if self.demo else 'MSP'} · отсчётов: {run.samples} · "
                                  f"{now - run.first} мс · макс. пауза опроса: {run.max_gap} мс")
        if run.incident:
            self._finish()
            return
        if awaiting_audit:
            if not after_inventory:
                if run.samples == 2:
                    self.reader.scan()
                return
            self.audit = analyze(self.reader, self.app.cfg, None if self.monitor else run.channel,
                                 snapshot=self.context["model"]["snapshot"])
            blocked = self.audit["conflicts"] or self.audit["unknown"]
            self.evidence.configure(text=describe(self.audit),
                                    text_color=theme.WARNING if blocked else theme.TEXT)
            self.evidence.pack(fill="x", padx=16, pady=(4, 10), before=self._channel_grid)
            if not self.monitor and blocked:
                self._finish()
                return
            run.started = now
        if self.monitor:
            self.message.configure(text="Сбор статистики MSP · 2 с. Не двигайте переключатели.")
            if now - run.started >= 2000:
                self._finish()
        elif run.result != "waiting":
            self._finish()
        else:
            self.progress.set(len(run.steps) + 1, run.positions)
            action = "ДЕМО" if self.demo else "USB"
            prompt = "" if self.demo else " · удерживайте 0,2 с"
            self.message.configure(text=f"{action} · Шаг {len(run.steps)+1}/{run.positions} · "
                                   f"только CH{run.channel} → {POSITIONS[run.target]}{prompt}")

    def _finish(self):
        run = self.run
        self.stop()
        result = run.result
        color = theme.SUCCESS
        text = (f"Проверено положений: {run.positions}/{run.positions}. " +
                ("Это демонстрация, платы не опрашивались." if self.demo else "Проверен только выбранный AUX."))
        if self.monitor or result == "waiting":
            color = theme.WARNING
            if self.audit["conflicts"]:
                result, text = "conflict", "Конфликт назначений. Устраните его и повторите VERIFY."
            elif self.audit["unknown"]:
                result, text = "unknown", "Недостаточно данных. Не переключайте AUX."
            else:
                result, text = "statistics", "Снята статистика. Движение AUX не проверялось."
                color = theme.TEXT
        self.report = dict(self.context, result=result, steps=run.steps, incident=run.incident,
                           statistics=run.statistics(), fc=self.audit)
        if run.incident:
            other = run.incident[3]
            text = f"Обнаружено движение CH{other}. Проверьте назначение AUX." if other else "Нет подтверждения за 15 с."
            if not self.demo:
                try:
                    self.app.blackbox.record(run.incident)
                    self.replay()
                except (OSError, ValueError, RecursionError):
                    text += " Не удалось записать журнал."
        self.message.configure(text=("ДЕМО · " if self.demo else "USB · ") +
                               ("" if self.monitor else f"CH{run.channel}: ") + text,
                               text_color=theme.DANGER if run.incident else color)
        self.app._set_status("Демонстрация завершена" if self.demo else "Опрос по USB завершён",
                             theme.DANGER if run.incident else color)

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
        self._activity(False)
        self.message.configure(text="Тест остановлен. Данные не обновляются.", text_color=theme.TEXT_MUTED)

    def export(self):
        if self.report and self._selection() != self.selection:
            self._invalidate()
            return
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
