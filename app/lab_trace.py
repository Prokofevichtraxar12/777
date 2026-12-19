"""Offline reader and BLACKBOX analysis for the bounded /zn-trace ring."""

from collections import Counter, defaultdict
from dataclasses import dataclass
import json
from pathlib import Path
from typing import NamedTuple

from config_gen import RATES


class Event(NamedTuple):
    ms: int
    nonce: int
    rate: int
    denom: int
    kind: int
    channel: int
    noise: int
    age: int


@dataclass(frozen=True)
class Trace:
    role: str
    first_hz: int
    step_hz: int
    channels: int
    total: int
    events: tuple[Event, ...]

    def frequency(self, event):
        if event.channel != 255:
            return self.first_hz + event.channel * self.step_hz
        return None

    def export(self):
        return dict(version=1, role=self.role, first_hz=self.first_hz, step_hz=self.step_hz,
                    channels=self.channels, total=self.total, events=[list(e) for e in self.events])


KINDS = ("пропуск RX", "RC", "SYNC", "данные", "согласование", "телеметрия",
         "неполный кадр / модель", "нет свежего входа", "пропуск LBT", "запись настройки")
GRIDS = {(2400400000, 1000000, 80), (2400400000, 1000000, 100), (2103125000, 6250000, 96)}
REFERENCE_MS = 150
AGE_SATURATED = 65534
AGE_UNKNOWN = 65535
UINT32 = 2**32


def _unique_object(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError
    return obj


def _read(path, limit):
    with Path(path).open("rb") as source:
        raw = source.read(limit + 1)
    if len(raw) > limit:
        raise ValueError("Слишком большой файл журнала.")
    try:
        return json.loads(raw.decode("utf-8-sig"), object_pairs_hook=_unique_object)
    except (ValueError, RecursionError):
        raise ValueError("Нужен JSON в UTF-8 без повторяющихся полей.") from None


def parse(obj):
    # Only the public wire schema is eligible for replay. In particular no
    # extension fields, metadata, free text, booleans or floating-point IDs.
    if not isinstance(obj, dict) or set(obj) != {"version", "role", "first_hz", "step_hz",
                                               "channels", "total", "events"}:
        raise ValueError("Ожидался журнал /zn-trace без дополнительных полей.")
    role, total, rows = obj["role"], obj["total"], obj["events"]
    grid = obj["first_hz"], obj["step_hz"], obj["channels"]
    if (any(type(v) is not int for v in (*grid, obj["version"], total))
            or obj["version"] != 1 or role not in ("RX", "TX") or grid not in GRIDS
            or not 0 <= total < UINT32 or not isinstance(rows, list) or len(rows) != min(total, 256)):
        raise ValueError("Проверьте версию, роль, сетку и длину журнала /zn-trace.")
    events = []
    kinds = range(7) if role == "RX" else (1, 2, 3, 4, 5, 7, 8, 9)
    for i, row in enumerate(rows, 1):
        if not isinstance(row, list) or len(row) != 8 or any(type(v) is not int for v in row):
            raise ValueError(f"Запись {i}: нужны восемь целых чисел.")
        e = Event(*row)
        if not (0 <= e.ms < UINT32 and 0 <= e.nonce <= 255 and e.rate in RATES
                and e.denom in (1, 2, 4, 8, 16) and e.kind in kinds
                and (0 <= e.channel < grid[2] or e.channel == 255)
                and -128 <= e.noise <= 0 and 0 <= e.age <= AGE_UNKNOWN):
            raise ValueError(f"Запись {i}: неверное значение для роли {role}.")
        if events and elapsed(events[-1], e) >= UINT32 // 2:
            raise ValueError(f"Запись {i}: нарушен порядок времени.")
        events.append(e)
    return Trace(role, *grid, total, tuple(events))


def load(path):
    return parse(_read(path, 65536))


def elapsed(a, b):
    return (b.ms - a.ms) % UINT32


def continuous(a, b):
    # A restart, retune or a missing observation is not a measured RF loss.
    return (b.nonce == (a.nonce + 1) % 256 and a.rate == b.rate
            and 500 <= elapsed(a, b) * a.rate <= 1500)


def _anchors(trace):
    for i, e in enumerate(trace.events):
        if e.kind in (1, 2, 3, 4) and e.channel != 255:
            yield i, (e.nonce, e.rate, e.denom, e.kind, trace.frequency(e))


def _alignment(tx, rx):
    """Vote for a single ring-index offset. Never pair by absolute millis."""
    index = defaultdict(list)
    for i, key in _anchors(tx):
        index[key].append(i)
    votes = Counter()
    frequencies = defaultdict(set)
    for j, key in _anchors(rx):
        for i in index.get(key, ()):
            votes[i - j] += 1
            frequencies[i - j].add(key[-1])
    best = votes.most_common(2)
    offset, hits = best[0] if best else (0, 0)
    result = dict(status="insufficient", anchors=hits, runner_up=best[1][1] if len(best) > 1 else 0)
    if hits < 4 or len(frequencies[offset]) < 2:
        return result
    if result["runner_up"] >= hits / 2:
        return dict(result, status="ambiguous")
    start = max(0, -offset)
    end = min(len(rx.events), len(tx.events) - offset)
    # Abstain on any break in the common window, including drift larger
    # than half a slot. Equal-length logs need not cover the same time.
    for j in range(start, end):
        i = j + offset
        t, r = tx.events[i], rx.events[j]
        drift = elapsed(tx.events[start + offset], t) - elapsed(rx.events[start], r)
        # Inhibited RC proves reception even though it cannot anchor a pair.
        received = 1 if r.kind == 6 else r.kind
        if ((t.nonce, t.rate, t.denom) != (r.nonce, r.rate, r.denom)
                or abs(drift) * t.rate > 500
                or (j > start and (not continuous(tx.events[i-1], t)
                                   or not continuous(rx.events[j-1], r)))
                or (received in (1, 2, 3, 4) and
                    (t.kind != received or (255 not in (r.channel, t.channel)
                                            and tx.frequency(t) != rx.frequency(r))))):
            return dict(result, status="inconsistent")
    return dict(result, status="estimated", tx_minus_rx=offset, overlap=end - start)


def _loss_reason(rx, event, tx, index):
    if tx is None or not 0 <= index < len(tx.events):
        return "unpaired"
    t = tx.events[index]
    if t.kind >= 5:
        return {5: "telemetry", 7: "stale", 8: "lbt", 9: "write"}[t.kind]
    if t.channel == 255 or event.channel == 255:
        return "unknown_channel"
    if tx.frequency(t) != rx.frequency(event):
        return "frequency"
    return "reception"


def _summary(trace, tx=None, offset=0):
    events = trace.events
    counts = Counter(e.kind for e in events)
    peaks = []
    breaks = []
    start = 0
    maximum = None
    reasons = Counter()
    causes = Counter()
    for i, e in enumerate(events):
        if i and not continuous(events[i-1], e):
            breaks.append(i + 1)
        if e.kind == 0:
            reason = _loss_reason(trace, e, tx, i + offset)
            reasons[reason] += 1
            causes[reason] += 1
        elif e.kind != 1:
            causes[{2: "sync", 3: "data", 4: "negotiation", 5: "reserved",
                    6: "partial", 7: "stale", 8: "lbt", 9: "write"}[e.kind]] += 1
        if e.kind == 1 or i == len(events) - 1:
            # A pause cut by the ring boundary is only a lower bound; never
            # include it in the maximum between two observed RC events.
            duration = elapsed(events[start], e)
            complete = events[start].kind == e.kind == 1
            if complete and i > start:
                maximum = max(maximum or 0, duration)
            if duration >= REFERENCE_MS:
                peaks.append(dict(start=start + 1, end=i + 1, ms=duration, complete=complete,
                                  causes=dict(causes), discontinuity=bool(breaks and breaks[-1] > start + 1)))
            start = i
            causes.clear()
    # Keep the v1 incident encoding: AGE_SATURATED is a lower bound, not missing.
    ages = [e.age for e in events if e.age != AGE_UNKNOWN]
    return dict(total=trace.total, retained=len(events), kinds=[counts[k] for k in range(len(KINDS))],
                max_age_ms=max(ages, default=None), max_interval_ms=maximum,
                peaks=peaks, breaks=breaks, loss_reasons=dict(reasons))


def blackbox(traces):
    by_role = {trace.role: trace for trace in traces}
    if not by_role or len(by_role) != len(traces):
        raise ValueError("Выберите один журнал или пару TX и RX.")
    tx, rx = by_role.get("TX"), by_role.get("RX")
    alignment = _alignment(tx, rx) if tx and rx else dict(status="single")
    paired = alignment["status"] == "estimated"
    reports = {}
    if tx:
        reports["TX"] = _summary(tx)
    if rx:
        reports["RX"] = _summary(rx, tx if paired else None, alignment.get("tx_minus_rx", 0))
    usable = paired if tx and rx else bool(traces[0].events)
    return dict(usable=usable, alignment=alignment, reports=reports)


def save_incident(path, traces):
    destination = Path(path)
    if (destination.suffix.lower() != ".json"
            or destination.name.lower() in ("settings.json", "bench-cases.json")):
        raise ValueError("Нужно новое имя инцидента с расширением .json.")
    data = [parse(t.export()) for t in traces]
    incident = dict(incident=1, traces=[t.export() for t in data], expected=blackbox(data))
    with destination.open("x", encoding="utf-8") as output:
        json.dump(incident, output, separators=(",", ":"))


def replay(path):
    case = _read(path, 131072)
    if (not isinstance(case, dict) or set(case) != {"incident", "traces", "expected"}
            or type(case["incident"]) is not int or case["incident"] != 1
            or not isinstance(case["traces"], list) or len(case["traces"]) not in (1, 2)):
        raise ValueError("Нужен файл инцидента BLACKBOX.")
    traces = [parse(obj) for obj in case["traces"]]
    result = blackbox(traces)
    # JSON equality also distinguishes true from 1 and 1.0 from 1.
    try:
        same = json.dumps(result, sort_keys=True) == json.dumps(case["expected"], sort_keys=True)
    except RecursionError:
        same = False
    if not same:
        raise ValueError("Регрессия BLACKBOX: результат не совпадает с сохранённым отчётом.")
    return traces, result
