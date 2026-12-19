"""Реестр поддерживаемых устройств (ключи совпадают с пресетами flasher/milflasher.py)."""

DEVICES = {
    "tx12": {
        "name": "RadioMaster TX12",
        "role": "Передатчик (TX)",
        "chip": "ESP32 + SX1280",
        "description": "RadioMaster TX12 MK2 Internal 2.4GHz TX",
        "hint": "Персональный образ — только UART",
    },
    "sb_nano": {
        "name": "SpeedyBee Nano 2.4GHz",
        "role": "Приёмник (RX)",
        "chip": "ESP8285 + SX1280",
        "description": "SpeedyBee Nano 2.4GHz RX",
        "hint": "В этой сборке RX нет Wi-Fi",
    },
}

DEVICE_ORDER = ["tx12", "sb_nano"]
