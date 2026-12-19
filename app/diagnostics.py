"""Bench diagnostics. No vault access, serial commands, or firmware writes."""

import hashlib
import json
from pathlib import Path
import struct

from config_gen import BIND_RATES, RATES, atomic_update, fast_mask, radio_plan, render
from devices import RECEIVERS, TRANSMITTERS


POSITIONS = ("низ", "середина", "верх")
STEP_MS = 15000
HOLD_MS = 200


def radio_settings(cfg):
    bind = cfg.get("binding_rate", 50)
    if type(bind) is not int or bind not in BIND_RATES:
        raise ValueError("Неверная скорость привязки TX и RX.")
    plan, base, second = radio_plan(cfg)
    mask = fast_mask(cfg)
    return [*plan, *base, bind, *second, 128 if cfg.get("snapshot") else mask]


def build_expectation(cfg):
    """Wire settings and the complete public desktop profile, never the key."""
    settings = radio_settings(cfg)
    if any(not 0 <= n <= 65535 for n in settings):
        raise ValueError("Проверьте сохранённые настройки частот.")
    digest = hashlib.sha256(render(cfg).encode("utf-8")).digest()
    return struct.pack("<12H32s", *settings, digest)


def twin(pair, cfg, hz=24, mode="Wide", ratio=None, channel=7):
    """Exercise one 8-bit nonce cycle and its wrap. No RF propagation model."""
    tx, rx = pair
    if tx not in TRANSMITTERS or rx not in RECEIVERS:
        raise ValueError("Выберите поддерживаемые TX и RX.")
    if ratio is None:  # Telem Ratio = Std, as in zarnitsa_profiles.h
        ratio = 8 if hz == 3 else 4
    if hz not in RATES or mode not in ("Wide", "Hybrid") or ratio not in (2, 4, 8, 16):
        raise ValueError("Неизвестный режим радиолинии.")
    if channel not in range(6, 13):
        raise ValueError("Для теста нужен CH6–12.")
    settings = radio_settings(cfg)
    switch = settings[10] // 10 if settings[10] else settings[0]
    if switch not in (0, 17) and not 6 <= switch <= 12:
        raise ValueError("Для AUTO_TUNE нужен свободный CH6–12, 0 или 17+.")

    # Saturate the service queue on an established link. Mirror serviceSlot
    # and reserveWideRc, including the independent, full telemetry slot.
    arrivals = [[] for _ in range(8)]
    rotation = 0
    may_send = True
    for slot in range(512):
        nonce = slot % 256
        if nonce % ratio == 0:
            continue
        if ratio == 2:
            allowed = mode != "Wide" or ((nonce >> 1) & 1) == ((nonce >> 4) & 1)
        else:
            allowed = nonce % 4 == (2 if ratio == 4 else 0)
        if may_send and allowed:
            may_send = False
            continue
        may_send = True
        arrivals[0].append(slot)
        index = ((nonce & 7) + ((nonce >> 3) & 1)) % 8 if mode == "Wide" else rotation % 7
        if index < 7:
            arrivals[index + 1].append(slot)
        rotation += 1

    def gap(group, stride):
        # Drop exactly one RC sample by spanning two successive updates.
        return max(b - a for a, b in zip(group, group[stride:]) if a < 256)

    if any(len(group) < 3 for group in arrivals):
        raise ValueError("Не получен полный набор каналов.")
    # After a blackout RX needs the full set again. Worst wait for the
    # first complete frame over 256 possible resumption slots, inclusively.
    recovery = max(gap(group, 1) for group in arrivals)
    aux = arrivals[channel - 5]
    # Priority never takes more than four additional turns in eleven
    # Hybrid RC frames. Bound refresh under continuous movement without
    # assuming a particular sequence of pilot inputs or initial cursor.
    snapshot = mode == "Hybrid" and settings[-1] == 128
    priority = mode == "Hybrid" and not snapshot and bool(settings[-1])
    aux_gap = gap(arrivals[0], 11) if priority else gap(aux, 1)
    loss_gap = gap(arrivals[0], 22) if priority else gap(aux, 2)
    if snapshot:
        # Bound every cursor/handset state: consecutive secondary refreshes
        # are forbidden, each secondary gets a turn at least every 12 RC.
        stride = 2 if channel <= 9 else 12
        aux_gap = gap(arrivals[0], stride)
        loss_gap = gap(arrivals[0], stride * 2)
        recovery = gap(arrivals[0], 12)
    rc_loss = gap(arrivals[0], 2) * round(1_000_000 / hz) / 1000
    return dict(hz=hz, sf=RATES[hz], mode=mode, ratio=ratio, channel=channel,
                priority=priority, snapshot=snapshot,
                rc_loss_ms=round(rc_loss, 1), margin_ms=round(150 - rc_loss, 1),
                rc_ms=round(gap(arrivals[0], 1) * 1000 / hz),
                aux_ms=round(aux_gap * 1000 / hz),
                loss_ms=round(loss_gap * 1000 / hz),
                reacquire_ms=round(max(recovery, aux_gap) * 1000 / hz))


def position(value):
    if value <= 1200:
        return 0
    if 1400 <= value <= 1600:
        return 1
    if value >= 1800:
        return 2
    return -1


def verdict(expected, actual, other, elapsed, stable):
    if other:
        return "mapping"
    if elapsed >= STEP_MS:
        return "timeout"
    if actual == expected and stable >= HOLD_MS:
        return "ok"
    return "waiting"


class Passport:
    """Only observations are consumed. Never request ARM or a throttle change."""

    def __init__(self, channel, positions=3):
        if channel not in range(6, 13):
            raise ValueError("Нужен CH6–12.")
        if positions not in (2, 3):
            raise ValueError("Нужен двух- или трёхпозиционный переключатель.")
        self.channel = channel
        self.positions = positions
        self.result = "waiting"
        self.steps = []
        self.targets = []
        self.values = ()
        self.changed = []
        self.held_since = None
        self.incident = None
        self.samples = 0
        self.max_gap = 0

    def statistics(self):
        if not self.samples:
            return {}
        return dict(samples=self.samples, duration_ms=self.previous - self.first,
                    max_msp_gap_ms=self.max_gap, min_us=self.minimum, max_us=self.maximum)

    @property
    def target(self):
        return self.targets[len(self.steps)] if self.targets and self.result == "waiting" else None

    def observe(self, now, values, *, monitor=False):
        if self.result != "waiting":
            return
        if len(values) < 12 or any(not 750 <= v <= 2250 for v in values[:12]):
            raise ValueError("Нужны корректные данные CH1–12.")
        # Betaflight MSP_RC reports internal roll/pitch/yaw/throttle order,
        # regardless of the over-the-air AETR/TAER mapping.
        if values[3] > 1150 or values[4] > 1200:
            raise ValueError("Остановлено: проверьте газ и ARM (CH5).")
        current = position(values[self.channel - 1])
        if not self.values:
            if not monitor:
                order = [0, 2] if self.positions == 2 else [0, 1, 2]
                if current not in order:
                    raise ValueError("Не распознано исходное положение AUX. Проверьте настройки TX.")
                pivot = order.index(current) + 1
                self.targets = order[pivot:] + order[:pivot]
            self.baseline = tuple(values[:12])
            self.last = list(self.baseline)
            self.changed = [None] * 12
            self.minimum, self.maximum = list(self.baseline), list(self.baseline)
            self.first = self.previous = now
            self.started = now
        gap = now - self.previous
        if gap > 300:
            # Two distant samples don't prove that a position was held.
            self.held_since = None
        self.max_gap = max(self.max_gap, gap)
        self.previous = now
        self.samples += 1
        self.values = tuple(values[:12])
        for i, value in enumerate(self.values):
            self.minimum[i] = min(self.minimum[i], value)
            self.maximum[i] = max(self.maximum[i], value)
            if abs(value - self.last[i]) >= 20:
                self.changed[i] = now
                self.last[i] = value
        if monitor:
            return
        other = next((ch for ch in range(6, 13) if ch != self.channel and
                      abs(values[ch - 1] - self.baseline[ch - 1]) >= 250), 0)
        if current != self.target:
            self.held_since = None
        elif self.held_since is None:
            self.held_since = now
        stable = now - self.held_since if self.held_since is not None else 0
        elapsed = now - self.started
        status = verdict(self.target, current, other, elapsed, stable)
        if status == "ok":
            self.steps.append({"target": current, "observed_ms": elapsed - stable})
            self.started, self.held_since = now, None
            if len(self.steps) == self.positions:
                self.result = "ok"
        elif status != "waiting":
            # Minimal counterexample for the classifier, not a raw RC log.
            self.incident = [self.channel, self.target, current, other, int(elapsed >= STEP_MS)]
            if self.positions == 2:
                self.incident.append(2)
            self.result = status


class BlackBox:
    """A bounded, local history of quantized faults. No user-provided code."""

    def __init__(self, directory):
        self.path = Path(directory) / "bench-cases.json"

    def _cases(self):
        if not self.path.exists():
            return []
        if self.path.stat().st_size > 16384:
            raise ValueError("Слишком большой журнал стенда.")
        cases = json.loads(self.path.read_text(encoding="utf-8"))
        if not isinstance(cases, list) or len(cases) > 100:
            raise ValueError("Повреждён журнал стенда.")
        for case in cases:
            if (not isinstance(case, list) or len(case) not in (5, 6) or any(type(i) is not int for i in case)
                    or (len(case) == 6 and (case[5] != 2 or case[1] == 1))
                    or case[0] not in range(6, 13) or case[1] not in range(3)
                    or case[2] not in range(-1, 3) or case[3] not in (0, *range(6, 13))
                    or case[3] == case[0] or case[4] not in (0, 1) or not (case[3] or case[4])):
                raise ValueError("Неверная запись стенда.")
        return cases

    def record(self, incident):
        def append():
            cases = self._cases()
            if incident not in cases:
                return json.dumps([*cases[-99:], incident])

        # Re-read once if another window finished recording an incident.
        # A still-busy destination is reported by the caller, not overwritten.
        try:
            atomic_update(self.path, append)
        except FileExistsError:
            atomic_update(self.path, append)

    def replay(self):
        cases = self._cases()
        for case in cases:
            ch, expected, actual, other, timeout = case[:5]
            positions = case[5] if len(case) == 6 else 3
            # Drive the same state machine as the USB reader from a minimal
            # pair of synthetic samples, then exercise the corrected transition.
            values = [1000] * 12
            before = 2 - expected if positions == 2 else (expected - 1) % 3
            values[ch - 1] = 1000 + 500 * before
            run = Passport(ch, positions)
            run.observe(0, values)
            values[ch - 1] = (1000, 1500, 2000, 1300)[actual]
            if other:
                values[other - 1] = 2000
            run.observe(STEP_MS if timeout else 100, values)
            fault = "mapping" if other else "timeout"
            if run.result != fault or run.incident != case:
                raise ValueError(f"Повтор CH{ch}: пропущена ошибка {fault}.")
            corrected = Passport(ch, positions)
            corrected.observe(0, run.baseline)
            values = list(run.baseline)
            values[ch - 1] = 1000 + 500 * expected
            corrected.observe(100, values)
            corrected.observe(100 + HOLD_MS, values)
            if not corrected.steps:
                raise ValueError(f"Повтор CH{ch}: правильный переход не распознан.")
        return cases
