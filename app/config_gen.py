"""Генерация firmware/super_defines.txt из настроек приложения.

Сборка получает только открытые настройки. Персонализация идёт после неё.
"""

import hashlib
import os
import tempfile

SUPER_DEFINES_NAME = "super_defines.txt"

HEADER = (
    "### Зарница — сгенерировано автоматически, не редактируйте вручную.\n"
    "### Вне приложения прошивка не получит ключ из хранилища.\n"
)


def super_defines_path(repo_root):
    return os.path.join(repo_root, "firmware", SUPER_DEFINES_NAME)


def validate(cfg):
    errors = []
    phrase = cfg.get("binding_phrase", "").strip()
    if not phrase:
        errors.append("Не задана фраза биндинга (возьмите ключ из хранилища)")
    callsign = cfg.get("callsign", "").strip()
    if callsign and (len(callsign) > 16 or not callsign.isascii() or
                     not callsign.isprintable() or '"' in callsign):
        errors.append("Позывной: до 16 латинских символов")
    if cfg.get("autotune_enabled", True):
        ch = int(cfg.get("autotune_channel", 17))
        if not 0 <= ch <= 32:
            errors.append("AUTO_TUNE: канал должен быть 0..32 (17..32 = всегда авто)")
        # SX1280: 80 centres from 2400.4 to 2479.4 MHz. Sync (index 40)
        # remains available even if neither band includes it.
        subbands = {40 * 24 // 80}
        for band in (1, 2):
            fmin = int(cfg.get("band%d_min" % band, 2400 if band == 1 else 0))
            fmax = int(cfg.get("band%d_max" % band, 2480 if band == 1 else 0))
            if (fmin == 0 and fmax == 0):
                if band == 1:
                    errors.append("AUTO_TUNE: основной поддиапазон обязателен")
                continue
            if not 2400 <= fmin < fmax <= 2480:
                errors.append("AUTO_TUNE: поддиапазон %d вне 2400..2480 МГц "
                              "или min >= max" % band)
                continue
            subbands.update(i * 24 // 80 for i in range(fmin - 2400, fmax - 2400))
        if len(subbands) < 4:
            errors.append("AUTO_TUNE: выберите не менее 4 из 24 поддиапазонов вместе с SYNC")
        low, high = int(cfg.get("custom_min", 0)), int(cfg.get("custom_max", 0))
        if low or high:
            if not 2400 <= low < high <= 2480:
                errors.append("CUSTOM_FREQ: укажите границы в 2400..2480 МГц или 0,0")
            elif len({40 * 24 // 80} | {i * 24 // 80 for i in range(low - 2400, high - 2400)}) < 4:
                errors.append("CUSTOM_FREQ: нужно не менее 4 поддиапазонов вместе с SYNC")
    if cfg.get("relay_enabled"):
        led_ch = int(cfg.get("relay_led_channel", 0))
        if not 0 <= led_ch <= 16:
            errors.append("RELAY: канал LED должен быть 0..16")
    if cfg.get("failsafe_enabled"):
        fs_ch = int(cfg.get("failsafe_channel", 0))
        if not 1 <= fs_ch <= 16:
            errors.append("FAILSAFE: канал управления должен быть 1..16")
        for i in range(1, 5):
            ch = int(cfg.get("fs_ch%d" % i, 0))
            val = int(cfg.get("fs_val%d" % i, 0))
            if ch == 0:
                continue
            if not 1 <= ch <= 16:
                errors.append("FAILSAFE: пара %d — канал вне 1..16" % i)
            if not (-900 <= val <= 900 or 988 <= val <= 2012):
                errors.append("FAILSAFE: пара %d — значение вне -900..900/988..2012" % i)
    if cfg.get("txpower_enabled"):
        tp_ch = int(cfg.get("txpower_channel", 0))
        if not 1 <= tp_ch <= 16:
            errors.append("TX_POWER: канал управления должен быть 1..16")
        values = [int(cfg.get("txpower_p%d" % i, 0)) for i in range(1, 7)]
        used = 0
        for i, v in enumerate(values):
            if v != 0 and used == i:
                used += 1
        if used < 2:
            errors.append("TX_POWER: нужно минимум два ненулевых значения подряд")
    return errors


def binding_id(phrase):
    # Existing ExpressLRS identifier format; not a password hash.
    define = '-DMY_BINDING_PHRASE="%s"' % phrase.strip()
    return hashlib.md5(define.encode("utf-8"), usedforsecurity=False).hexdigest()[:12]


def render(cfg):
    lines = [HEADER]
    lines.append("-DZARNITSA_VAULT_BINDING\n")

    callsign = cfg.get("callsign", "").strip()
    if callsign:
        # Водяной знак владельца: имя устройства в прошивке (WiFi-сеть, LUA)
        lines.append('-DDEVICE_NAME="%s"\n' % callsign)

    if cfg.get("autotune_enabled", True):
        value = "%d,%d,%d,%d,%d" % (
            int(cfg.get("autotune_channel", 17)),
            int(cfg.get("band1_min", 2400)),
            int(cfg.get("band1_max", 2480)),
            int(cfg.get("band2_min", 0)),
            int(cfg.get("band2_max", 0)),
        )
        lines.append('-DAUTO_TUNE="%s"\n' % value)
        low, high = int(cfg.get("custom_min", 0)), int(cfg.get("custom_max", 0))
        lines.append(f'-DCUSTOM_FREQ="{low},{high},0"\n' if low or high else '!-DCUSTOM_FREQ\n')
    else:
        lines.append("!-DAUTO_TUNE\n!-DCUSTOM_FREQ\n")

    lines.append("-DLOCK_RATE_WHEN_ARMED\n")

    disconnect = int(cfg.get("disconnect_sec", 0))
    if disconnect > 0:
        lines.append("-DDISCONNECT_TIMEOUT_SEC=%d\n" % disconnect)

    if cfg.get("relay_enabled"):
        value = "0,0,0,%d,%d,%d" % (
            int(cfg.get("relay_led_channel", 8)),
            int(cfg.get("relay_led_pos", 31)),
            int(cfg.get("relay_led_mode", 0)),
        )
        lines.append('-DRELAY="%s"\n' % value)

    if cfg.get("failsafe_enabled"):
        parts = [str(int(cfg.get("failsafe_channel", 12))),
                 str(int(cfg.get("failsafe_delay_ms", 5000)))]
        for i in range(1, 5):
            parts.append(str(int(cfg.get("fs_ch%d" % i, 0))))
            parts.append(str(int(cfg.get("fs_val%d" % i, 0))))
        lines.append('-DFAILSAFE="%s"\n' % ",".join(parts))

    if cfg.get("txpower_enabled"):
        parts = [str(int(cfg.get("txpower_channel", 12)))]
        parts += [str(int(cfg.get("txpower_p%d" % i, 0))) for i in range(1, 7)]
        lines.append('-DTX_POWER="%s"\n' % ",".join(parts))

    return "".join(lines)


def write(repo_root, cfg):
    errors = validate(cfg)
    if errors:
        raise ValueError("\n".join(errors))
    path = super_defines_path(repo_root)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(render(cfg))
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)
    return path
