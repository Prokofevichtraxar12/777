"""Local BLACKBOX / SELF-SCAN. The CLI needs only the Python standard library."""

import argparse
import json
import sys

from lab_scan import scan
from lab_trace import (AGE_SATURATED, AGE_UNKNOWN, KINDS, REFERENCE_MS, blackbox,
                       elapsed, load, replay, save_incident)


ALIGNMENT = {
    "single": "один журнал, без сопоставления",
    "insufficient": "не хватает совпадений (нужно ≥4 на ≥2 частотах)",
    "ambiguous": "несколько правдоподобных сдвигов",
    "inconsistent": "слоты или ход часов расходятся",
    "estimated": "предположительное совпадение, не синхронизация часов",
}
REASONS = {
    "unpaired": "нет пары слотов; причина неизвестна",
    "sync": "SYNC",
    "data": "данные",
    "negotiation": "согласование",
    "reserved": "слот телеметрии",
    "partial": "неполный кадр или несовпадение модели",
    "telemetry": "разное расписание телеметрии",
    "stale": "у TX нет свежего входа от пульта",
    "lbt": "TX пропустил передачу по LBT",
    "write": "TX записывал настройки",
    "unknown_channel": "неизвестная частота",
    "frequency": "расхождение частот, проверьте карты",
    "reception": "TX отметил передачу на той же частоте; возможен срыв приёма",
}
WARNINGS = {
    "grid": "разные сетки",
    "mode": "разная скорость или телеметрия",
    "break": "разрыв слотов или смена режима",
    "overlap": "повтор или перекрытие записей",
    "small": "мало частот или отсчётов",
    "coverage": "покрытие меньше половины частот или отсчётов",
    "imbalance": "разница объёмов парных выборок более чем вдвое",
    "scatter": "большой разброс повторов",
}
ORDER = {2: ("A1", "A2"), 4: ("A1", "B1", "B2", "A2")}


def _ms(value):
    return "—" if value is None else f"{value} мс"


def _age(value, *, summary=False):
    if value is None or value == AGE_UNKNOWN:
        return "—"
    if value == AGE_SATURATED:
        value = f"≥{value}"
    elif summary:
        value = f"до {value}"
    return _ms(value) if summary else str(value)


def _timeline(trace):
    yield f"\n{trace.role}    №    +мс    слот   Гц  дел.  МГц        дБм   возраст (мс)    событие"
    for i, e in enumerate(trace.events, 1):
        hz = trace.frequency(e)
        mhz = "—" if hz is None else f"{hz / 1e6:.4f}"
        noise = "—" if e.noise == -128 else str(e.noise)
        yield (f"   {i:4} {elapsed(trace.events[0], e):6}    {e.nonce:3}   {e.rate:2}   {e.denom:2}   "
               f"{mhz:9}   {noise:>4}   {_age(e.age):>6}          {KINDS[e.kind]}")


def blackbox_text(traces, result):
    a = result["alignment"]
    lines = ["BLACKBOX  ·  " + ALIGNMENT[a["status"]]]
    if "anchors" in a:
        lines.append(f"Совпадений: {a['anchors']}, следующий вариант: {a['runner_up']}. "
                     "Счётчик слотов циклический. Общий сеанс не подтверждён.")
    if a["status"] == "estimated":
        lines.append(f"№ TX = № RX {a['tx_minus_rx']:+d}, общих слотов: {a['overlap']}.")
    lines.append(f"RXLOSS: {REFERENCE_MS} мс — ориентир, не сигнал контроллера. "
                 "SYNC, DATA, согласование и телеметрия занимают слоты без RC.")
    for role, s in result["reports"].items():
        age = "входа пульта" if role == "TX" else "готовой команды"
        lines.extend([f"\n{role}  ·  сохранено {s['retained']} из {s['total']} записей",
                      " · ".join(f"{KINDS[i]}: {n}" for i, n in enumerate(s["kinds"]) if n),
                      f"Пик между RC: {_ms(s['max_interval_ms'])} · "
                      f"возраст {age}: {_age(s['max_age_ms'], summary=True)}."])
        if not s["retained"]:
            lines.append("Нет записей. Сохраните журнал после прогона.")
        if s["breaks"]:
            lines.append("Разрывы / смена режима перед № " + ", ".join(map(str, s["breaks"])))
        for key, n in s["loss_reasons"].items():
            lines.append(f"Пропуски RX ({n}), гипотеза: {REASONS[key]}.")
        for p in s["peaks"]:
            duration = f"{p['ms']} мс" if p["complete"] else f"≥{p['ms']} мс (край журнала)"
            lines.append(f"Пауза RC, № {p['start']} → {p['end']}: {duration}.")
            if p["discontinuity"]:
                lines.append("  Разрыв журнала, причина неясна.")
            if p["causes"]:
                lines.append("  " + "; ".join(f"{REASONS[k]} ×{n}" for k, n in p["causes"].items()))
    for trace in traces:
        lines.extend(_timeline(trace))
    return "\n".join(lines)


def scan_text(result):
    order = " / ".join(ORDER[len(result["order"])])
    lines = [f"SELF-SCAN  ·  {order}  ·  слоты RX 0–4: {result['eligible']}",
             "Совпадающие центры: ≥2 отсчётов в каждом прогоне, ≥4 частот, ≥12 отсчётов на прогон.",
             "Вес частот одинаковый. A/A = A2 − A1. Плюс у B − A означает больше шума или потерь.",
             "Разброс — средняя абсолютная разница повторов. Ориентиры: 3 дБ и 10 п.п.",
             "Это сравнение на стенде, не доказательство источника помех."]
    for key, name, unit in (("noise_dbm", "Медиана фона, дБм", "дБ"), ("loss_pct", "Потери, %", "п.п.")):
        m = result[key]
        lines.append(f"\n{name}  ·  общих частот {len(m['rows'])} из {m['observed']}")
        lines.append(f"Использовано {m['matched']} из {m['totals']}")
        warnings = result["warnings"] + m["warnings"]
        lines.append("Не для выводов: " + "; ".join(WARNINGS[w] for w in warnings)
                     if warnings else "Выборка прошла проверку сопоставимости.")
        if m["rows"]:
            lines.append(f"A/A: {m['aa']:+.2f} {unit} · разброс A: {m['aa_spread']:.2f} {unit}")
            if "ba" in m:
                lines.append(f"B − A: {m['ba']:+.2f} {unit} · разброс B: {m['bb_spread']:.2f} {unit}")
            lines.append("МГц          " + order + "  ·  число отсчётов")
            for row in m["rows"]:
                values = " / ".join(f"{v:.2f}" for v in row["values"])
                lines.append(f"{row['hz'] / 1e6:.4f}    {values}  ·  {row['n']}")
    return "\n".join(lines)


def _error(exc):
    if isinstance(exc, FileExistsError):
        return "Файл уже существует. Выберите новое имя."
    if isinstance(exc, OSError):
        return "Не удалось открыть или записать локальный файл."
    return str(exc)


def open_lab(parent):
    import customtkinter as ctk
    from tkinter import filedialog
    import theme
    from controls import LogBox, card, ghost_button, h1, wrap

    win = ctk.CTkToplevel(parent)
    win.title("Зарница  ·  Радиолаборатория")
    win.transient(parent.winfo_toplevel())
    win.geometry("930x650")
    win.minsize(760, 500)
    win.configure(fg_color=theme.BG_APP)
    win.bind("<Escape>", lambda _: win.destroy())
    current = []
    types = [("JSON", "*.json"), ("Все файлы", "*")]

    def display(text, traces=()):
        current[:] = traces
        save.configure(state="normal" if current else "disabled")
        report.configure(state="normal")
        report.delete("1.0", "end")
        report.insert("1.0", text)
        report.see("1.0")
        report.configure(state="disabled")

    def choose(labels):
        traces = []
        try:
            for label in labels:
                path = filedialog.askopenfilename(parent=win, title="Открыть: " + label, filetypes=types)
                if not path:
                    return
                if label == "Инцидент":
                    data, result = replay(path)
                    display("Повтор совпал с эталоном.\n" + blackbox_text(data, result))
                    return
                trace = load(path)
                if label != "TX или RX" and trace.role != ("TX" if label == "TX" else "RX"):
                    raise ValueError("Проверьте роль журнала для шага " + label + ".")
                traces.append(trace)
            if labels[0] == "A1":
                display(scan_text(scan(traces)))
            else:
                display(blackbox_text(traces, blackbox(traces)), traces)
        except (ValueError, OSError) as exc:
            display(_error(exc))

    def export():
        path = filedialog.asksaveasfilename(parent=win, initialfile="incident.json", filetypes=types,
                                            defaultextension=".json", confirmoverwrite=False)
        if path:
            try:
                save_incident(path, current)
                message = "Инцидент сохранён."
            except (ValueError, OSError) as exc:
                message = _error(exc)
            display(message + "\n" + blackbox_text(current, blackbox(current)), current)

    def row(title, buttons):
        bar = card(win)
        bar.pack(fill="x", padx=16, pady=5)
        ctk.CTkLabel(bar, text=title, text_color=theme.ACCENT_HOVER, font=theme.FONT_H2,
                     width=100).pack(side="left", padx=7)
        for text, labels in buttons:
            button = ghost_button(bar, text, (lambda steps=labels: choose(steps)) if labels else export,
                                  font=theme.FONT_SMALL, width=106)
            button.pack(side="left", padx=4, pady=12)
        return button

    h1(win, "Радиолаборатория", "scope").pack(anchor="w", padx=20, pady=(18, 7))
    wrap(ctk.CTkLabel(win, font=theme.FONT_BODY, text_color=theme.TEXT_MUTED, wraplength=710,
                      text="Снимите винты и выключите ARM. Wi-Fi прерывает управление. После прогона "
                           "подключитесь к каждой плате по Wi-Fi и сохраните http://10.0.0.1/zn-trace "
                           "как JSON. Программа читает только локальные файлы.")).pack(
                               fill="x", padx=20, pady=(0, 10))
    save = row("BLACKBOX", [("Один журнал", ("TX или RX",)), ("Пара TX + RX", ("TX", "RX")),
                            ("Повторить…", ("Инцидент",)), ("Сохранить инцидент…", None)])
    row("SELF-SCAN", [("Контроль A/A", ORDER[2]), ("Сравнить A/B/B/A", ORDER[4])])
    report = LogBox(win, font=theme.FONT_MONO, fg_color=theme.BG_INPUT, text_color=theme.TEXT,
                    border_color=theme.BORDER, border_width=1, corner_radius=12,
                    wrap="word", padx=10, pady=10, spacing3=3)
    report.pack(fill="both", expand=True, padx=16, pady=(10, 16))
    display("BLACKBOX\nОткройте один журнал или выберите TX и RX одного прогона. "
            "Сохранение создаёт открытый JSON с событиями и эталоном отчёта. "
            "Повтор проверяет анализатор, а не платы.\n\n"
            "SELF-SCAN\nПроведите на экранированном стенде отдельные прогоны RX одинаковой "
            "длительности. Меняйте только проверяемый фактор: A — исходное состояние, "
            "B — изменённое. Не меняйте положение плат, мощность, режим и сетку. "
            "Выберите файлы по порядку A1, B1, B2, A2 или два прогона A1, A2 без изменений.")
    return win


def main(argv=None):
    parser = argparse.ArgumentParser(description="Радиолаборатория · локальные журналы /zn-trace")
    commands = parser.add_subparsers(dest="command", required=True)
    for name, help_text in (("blackbox", "один журнал или пара TX и RX"),
                            ("replay", "проверить инцидент"),
                            ("scan", "прогоны RX: A/A или A/B/B/A")):
        cmd = commands.add_parser(name, help=help_text)
        cmd.add_argument("paths", nargs=1 if name == "replay" else "+", metavar="JSON")
        cmd.add_argument("--text", action="store_true", help="русский текст вместо JSON")
        if name != "replay":
            cmd.add_argument("--strict", action="store_true", help="код 1 при недостатке данных")
        if name == "blackbox":
            cmd.add_argument("--save", metavar="JSON", help="создать файл инцидента")
    args = parser.parse_args(argv)
    try:
        if args.command == "replay":
            traces, result = replay(args.paths[0])
        else:
            if len(args.paths) not in ((2, 4) if args.command == "scan" else (1, 2)):
                parser.error("Неверное количество журналов.")
            traces = [load(path) for path in args.paths]
            if args.command == "scan":
                result = scan(traces)
            else:
                result = blackbox(traces)
                if args.save:
                    save_incident(args.save, traces)
        if args.text:
            print(scan_text(result) if args.command == "scan" else blackbox_text(traces, result))
        else:
            print(json.dumps(result, sort_keys=True))
        return int(getattr(args, "strict", False) and not result["usable"])
    except (ValueError, OSError) as exc:
        print(_error(exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
