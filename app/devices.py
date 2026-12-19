"""Каталог аппаратуры. Наличие платы в каталоге не означает поддержку записи."""

import json
import re
from dataclasses import dataclass
from pathlib import Path

DEVICES = {
    "tx12": {
        "name": "RadioMaster TX12 MK2",
        "target": ("radiomaster", "tx_2400", "tx12"),
        "vendor": "RadioMaster",
        "model": "TX12 MK2",
        "role": "Передатчик (TX)",
        "chip": "ESP32 + SX1280",
        "description": "RadioMaster TX12 MK2 Internal 2.4GHz TX",
        "wifi_hint": "Сеть Zarnitsa TX, пароль задаётся на плате",
    },
    "micro1w": {
        "name": "BETAFPV Micro TX 1W",
        "target": ("betafpv", "tx_2400", "micro1w"),
        "vendor": "BETAFPV",
        "model": "Micro TX 1W",
        "role": "Передатчик (TX)",
        "chip": "ESP32 + SX1280",
        "description": "BETAFPV 2.4GHz 1W Micro TX",
        "wifi_hint": "Сеть Zarnitsa TX, пароль задаётся на плате",
    },
    "sb_nano": {
        "name": "SpeedyBee Nano 2,4 ГГц",
        "target": ("speedybee", "rx_2400", "ss24d"),
        "vendor": "SpeedyBee",
        "model": "Nano",
        "role": "Приёмник (RX)",
        "chip": "ESP8285 + SX1280",
        "description": "SpeedyBee Nano 2.4GHz RX",
        "wifi_hint": "Сеть Zarnitsa RX, пароль задаётся на плате",
    },
    "bf_nano": {
        "name": "BETAFPV Nano 2,4 ГГц",
        "target": ("betafpv", "rx_2400", "nano"),
        "vendor": "BETAFPV",
        "model": "Nano",
        "role": "Приёмник (RX)",
        "chip": "ESP8285 + SX1280",
        "description": "BETAFPV 2.4GHz Nano RX",
        "wifi_hint": "Сеть Zarnitsa RX, пароль задаётся на плате",
    },
}

TRANSMITTERS = ("tx12", "micro1w")
RECEIVERS = ("sb_nano", "bf_nano")
DEVICE_ORDER = [*TRANSMITTERS, *RECEIVERS]
BANDS = {"2400": "2,4 ГГц", "900": "900 МГц", "dual": "2,4 ГГц + 900 МГц"}


@dataclass(frozen=True)
class Device:
    target: tuple
    vendor: str
    model: str
    platform: str
    preset: str = ""

    @property
    def role(self):
        return self.target[1].split("_")[0]

    @property
    def band(self):
        return BANDS[self.target[1].split("_")[1]]

    @property
    def display_model(self):
        # Only the label is localized. Binary targets and search aliases stay intact.
        name = re.sub(r"\b2\.4\s*GHz\b", "2,4 ГГц", self.model, flags=re.I)
        return re.sub(r"\b(\d+)\s*MHz\b", r"\1 МГц", name, flags=re.I)

    @property
    def display_vendor(self):
        return {"Generic targets used as a base": "Универсальные", "DIY devices": "Самосборные"}.get(
            self.vendor, self.vendor)


def catalog(repo_root):
    # Only explicit flasher presets can be selected for a firmware operation.
    devices = []
    for preset in DEVICE_ORDER:
        d = DEVICES[preset]
        devices.append(Device(d["target"], d["vendor"], d["model"], d["chip"], preset))
    supported = {d.target for d in devices}
    if not repo_root:
        return devices
    try:
        path = Path(repo_root) / "firmware" / "hardware" / "targets.json"
        targets = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return devices
    if not isinstance(targets, dict):
        return devices
    for vendor_id, vendor in targets.items():
        if not isinstance(vendor, dict) or not isinstance(vendor.get("name"), str):
            continue
        for group, rows in vendor.items():
            role, _, band = group.partition("_")
            if role not in ("tx", "rx") or band not in BANDS or not isinstance(rows, dict):
                continue
            for key, row in rows.items():
                target = (vendor_id, group, key)
                if target in supported or not isinstance(row, dict):
                    continue
                if not all(isinstance(row.get(k), str) for k in ("product_name", "platform")):
                    continue
                make = vendor["name"]
                model = row["product_name"].strip()
                if model.casefold().startswith(make.casefold() + " "):
                    model = model[len(make):].strip()
                model = model.removesuffix(" " + role.upper())
                devices.append(Device(target, make, model, row["platform"].upper()))
    return devices


def search(devices, role, vendor="", query=""):
    terms = query.casefold().split()
    return [d for d in devices if d.role == role and (not vendor or vendor in (d.vendor, d.display_vendor))
            and all(t in f"{d.vendor} {d.model} {d.display_vendor} {d.display_model} {d.band}".casefold()
                    for t in terms)]
