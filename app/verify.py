"""Betaflight VERIFY: interpret observations, never write to a controller."""

from struct import iter_unpack

from bench_msp import (ADJUSTMENT_RANGES, API_VERSION, FC_VARIANT, FC_VERSION,
                       MODE_RANGES, MODE_RANGES_EXTRA, RX_MAP)
from config_gen import switch_assignments, validate


# Permanent IDs, not positions in STATUS. Don't export custom FC names.
MODES = {
    0: "ARM", 1: "ANGLE", 2: "HORIZON", 4: "ANTI GRAVITY", 5: "MAG", 6: "HEADFREE",
    7: "HEADADJ", 8: "CAMSTAB", 12: "PASSTHRU", 13: "BEEPER", 15: "LEDLOW",
    17: "CALIB", 19: "OSD DISABLE", 20: "TELEMETRY", 23: "SERVO1", 24: "SERVO2",
    25: "SERVO3", 26: "BLACKBOX", 27: "FAILSAFE", 28: "AIR MODE", 29: "3D",
    30: "FPV ANGLE MIX", 31: "BLACKBOX ERASE", 32: "CAMERA 1", 33: "CAMERA 2",
    34: "CAMERA 3", 35: "FLIP OVER", 36: "PREARM", 37: "GPS BEEP", 39: "VTX PIT",
    40: "USER1", 41: "USER2", 42: "USER3", 43: "USER4", 45: "PARALYZE",
    46: "GPS RESCUE", 47: "ACRO TRAINER", 48: "VTX CONTROL DISABLE",
    49: "LAUNCH CONTROL", 50: "MSP OVERRIDE", 51: "STICK COMMANDS DISABLE",
    52: "BEEPER MUTE", 53: "READY", 54: "LAP TIMER RESET",
    55: "CHIRP", 56: "AUTOPILOT", 57: "WP CAPTURE", 58: "LAUNCH",
}
LIMITS = ("Не проверены миксы и модель пульта, внешние выходы, радиоканал и реакция "
          "на потерю связи. Это не разрешение на полёт.")


def mode_name(number):
    return MODES.get(number, f"BOX#{number}")


def positions(model):
    return 2 if model.get("snapshot") and model["channel"] == 9 else 3


def analyze(reader, cfg, channel, *, snapshot=False):
    """Separate incomplete evidence from positive conflicts and observations."""
    info = reader.info
    unknown, conflicts, ranges, adjustments, links = [], [], [], [], []
    api, version = info.get(API_VERSION), info.get(FC_VERSION)
    if not api or len(api) != 3 or api[:2] != b"\0\1":
        api = None
        unknown.append("версия API MSP")
    elif not 40 <= api[2] <= 49:
        unknown.append("неподдерживаемый API MSP")
    # Since API 1.47 USB can append a Pascal string. Retain only the
    # numeric version; never copy a board-provided string to the passport.
    if (not version or len(version) < 3 or not version[0]
            or (len(version) > 3 and version[3] != len(version) - 4)):
        version = None
        unknown.append("версия FC")
    else:
        major, minor, patch = version[:3]
        version = f"{2000 + major if major >= 25 else major}.{minor}.{patch}"
    btfl = info.get(FC_VARIANT) == b"BTFL"
    if not btfl:
        unknown.append("не подтверждён Betaflight")
    supported = btfl and api and 40 <= api[2] <= 49

    # MSP_RC reports logical channels; config_gen assigns over-the-air channels.
    mapping = info.get(RX_MAP) if supported else None
    if not mapping or len(mapping) not in (8, 18) or sorted(mapping) != list(range(len(mapping))):
        unknown.append("карта RX_MAP")
        mapping = None
    elif any(i != ch for i, ch in enumerate(mapping) if i >= 4):
        conflicts.append("RX_MAP: AUX переставлены. Сверьте карту каналов FC и TX.")

    def wire(ch):
        if not mapping:
            return None
        return mapping[ch - 1] + 1 if ch <= len(mapping) else ch

    def rows(command, width, name):
        data = info.get(command) if supported else None
        if not data or len(data) % width:
            unknown.append(name)
            return []
        return list(iter_unpack(f"{width}B", data))

    modes = rows(MODE_RANGES, 4, "диапазоны Modes")
    extra = info.get(MODE_RANGES_EXTRA)
    if (not extra or extra[0] != len(modes) or len(extra) != 1 + 3 * len(modes)
            or any(extra[1 + 3 * i] != row[0] or extra[2 + 3 * i] > 1 for i, row in enumerate(modes))):
        unknown.append("связи Modes")
        extra = None

    def check_range(ch, name, low, high):
        # Betaflight tests [start, end); use the declared discrete positions,
        # never infer the selected OTA mode from a single MSP_RC reading.
        if ch > 12:
            conflicts.append(f"{name}: CH{ch} не передаётся как независимый AUX.")
        elif ch == 5 or snapshot:
            points = (1000, 2000) if ch in (5, 9) else (1000, 1500, 2000)
            if not any(low <= point < high for point in points):
                conflicts.append(f"{name}: CH{ch}, {low}–{high} мкс — нет подходящего положения.")

    busy = {}
    for i, (box, aux, start, end) in enumerate(modes):
        name = mode_name(box)
        # linkedTo is a permanent ID (zero means no link). A link can
        # occupy an empty range and need not be set in the current STATUS.
        linked = extra[3 + 3 * i] if extra else 0
        if linked:
            link = f"{name} ← {mode_name(linked)}"
            links.append(link)
            available = getattr(reader, "box_ids", None)
            if not available or any(mode not in MODES or mode not in available for mode in (box, linked)):
                unknown.append(f"связь Modes #{i+1}: {link}")
            if box == 0:
                conflicts.append("ARM связан с другим режимом. Проверьте Modes.")
        if start == end and start <= 48:
            continue
        if not 0 <= start < end <= 48 or aux >= 14:
            unknown.append(f"Modes #{i+1}")
            continue
        ch = aux + 5
        if box not in MODES:
            unknown.append(f"режим {name} на CH{ch}")
        low, high = 900 + 25 * start, 900 + 25 * end
        check_range(ch, name, low, high)
        ranges.append(dict(mode=name, channel=ch, start_us=low, end_us=high))
        busy.setdefault(ch, set()).add(name)
        if box == 0 and (ch != 5 or low <= 1200):
            conflicts.append(f"ARM на CH{ch}, {low}–{high} мкс. Требуется CH5 вне нижнего положения.")
    if modes and not any(row["mode"] == "ARM" for row in ranges):
        unknown.append("нет диапазона ARM на CH5")

    # API 1.48 added uint16 center/scale to each adjustment.
    width = 10 if api and api[2] >= 48 else 6
    for i, row in enumerate(rows(ADJUSTMENT_RANGES, width, "диапазоны Adjustments")):
        _, aux, start, end, function, control = row[:6]
        if start == end and start <= 48:
            continue
        if not 0 <= start < end <= 48 or max(aux, control) >= 14:
            unknown.append(f"Adjustments #{i+1}")
            continue
        adjustments.append(dict(function=function, enable=aux + 5, control=control + 5,
                                start_us=900 + 25 * start, end_us=900 + 25 * end))
        check_range(aux + 5, f"ADJ#{function}", 900 + 25 * start, 900 + 25 * end)
        if control + 5 > 12:
            conflicts.append(f"ADJ#{function}: CH{control + 5} не передаётся как независимый AUX.")
        for ch in (aux + 5, control + 5):
            busy.setdefault(ch, set()).add(f"ADJ#{function}")

    # A saved Snapshot profile must obey its switch restrictions even if
    # the test AUX is unrelated. Check the public settings without a vault.
    profile_errors = []
    if cfg.get("snapshot"):
        profile_errors = validate(dict(cfg, binding_phrase="VERIFY"))
        conflicts.extend(profile_errors)
    assignments = switch_assignments(cfg)
    for ch, labels in assignments.items():
        # TX_POWER reads handset channels locally, before OTA encoding.
        max_channel = 16 if labels == ["TX_POWER"] else 12
        if len(labels) > 1 or not 6 <= ch <= max_channel:
            conflicts.append(f"CH{ch}: проверьте {', '.join(labels)} в «Связь».")
    for ch, names in busy.items():
        labels = assignments.get(wire(ch), [])
        if ch == channel:
            labels = [*labels, "тест AUX"]
        if labels:
            conflicts.append(f"CH{ch} FC: {', '.join(sorted(names))} ↔ {', '.join(labels)}.")
    if channel in assignments:
        conflicts.append(f"CH{channel} занят в «Связь»: {', '.join(assignments[channel])}.")

    candidates = [ch for ch in range(6, 13) if ch not in busy and ch not in assignments]
    if unknown or profile_errors or not mapping or any(wire(ch) != ch for ch in range(5, 13)):
        candidates = []
    return dict(variant="BTFL" if btfl else None, api=f"{api[1]}.{api[2]}" if api else None,
                version=version, test_channel=channel, candidates=candidates,
                pid_profile=reader.profile, rx_map=list(mapping) if mapping else None,
                active=[mode_name(box) for box in reader.active_modes] if supported else [], ranges=ranges,
                adjustments=adjustments, links=links, assignments=assignments,
                unknown=unknown, conflicts=conflicts, limits=LIMITS)


def describe(audit):
    lines = [f"{audit['variant'] or '?'} {audit['version'] or '?'} · API {audit['api'] or '?'} · "
             f"PID #{audit['pid_profile'] + 1} · активны в STATUS: {', '.join(audit['active']) or '—'}"]
    if audit["conflicts"]:
        lines.append("Конфликт: " + " ".join(audit["conflicts"]) + " Сверьте «Связь» и Modes.")
    if audit["unknown"]:
        lines.append("Неизвестно: " + ", ".join(audit["unknown"]) + ". Проверьте вручную в Betaflight.")
    if not audit["conflicts"] and not audit["unknown"]:
        scope = f" и тестом CH{audit['test_channel']}" if audit["test_channel"] else ""
        lines.append(f"В прочитанных назначениях пересечений с профилем{scope} не найдено.")
    if audit["rx_map"]:
        lines.append("Входы FC (крен, тангаж, рыскание, газ, AUX…): " +
                     " · ".join(f"CH{ch+1}" for ch in audit["rx_map"]))
    if audit["ranges"]:
        lines.append("Modes (мкс): " + " · ".join(
            f"CH{r['channel']} {r['mode']} {r['start_us']}–{r['end_us']}" for r in audit["ranges"]))
    if audit["links"]:
        lines.append("Связи: " + ", ".join(audit["links"]))
    if audit["adjustments"]:
        lines.append("Adjustments: " + " · ".join(
            f"#{r['function']} CH{r['enable']} → CH{r['control']}" for r in audit["adjustments"]))
    lines.append("Локальная «Связь»: " + (" · ".join(
        f"CH{ch} {', '.join(names)}" for ch, names in audit["assignments"].items()) or "нет назначений"))
    if audit["candidates"]:
        lines.append("Без прочитанных назначений: " + ", ".join(f"CH{ch}" for ch in audit["candidates"])
                     + ". Проверьте выходы и миксы вручную.")
    return "\n".join(lines)
