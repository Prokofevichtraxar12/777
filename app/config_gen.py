"""Генерация firmware/super_defines.txt из настроек приложения.

super_defines.txt обрабатывается после user_defines.txt и входит в .gitignore
прошивки — секреты (фраза биндинга) не попадают в git.
"""

import os

SUPER_DEFINES_NAME = "super_defines.txt"

HEADER = (
    "### MILStudio — сгенерировано автоматически, не редактируйте вручную.\n"
    "### Файл в .gitignore: ключи биндинга не уходят в репозиторий.\n"
)


def super_defines_path(repo_root):
    return os.path.join(repo_root, "firmware", SUPER_DEFINES_NAME)


def validate(cfg):
    errors = []
    phrase = cfg.get("binding_phrase", "").strip()
    if not phrase:
        errors.append("Не задана фраза биндинга (возьмите ключ из хранилища)")
    if cfg.get("autotune_enabled"):
        ch = int(cfg.get("autotune_channel", 7))
        if not 0 <= ch <= 12:
            errors.append("AUTO_TUNE: канал AUX должен быть 0..12")
        for band in (1, 2):
            fmin = int(cfg.get("band%d_min" % band, 0))
            fmax = int(cfg.get("band%d_max" % band, 0))
            if (fmin == 0 and fmax == 0):
                if band == 1:
                    errors.append("AUTO_TUNE: основной поддиапазон обязателен")
                continue
            if not 2100 <= fmin < fmax <= 2700:
                errors.append("AUTO_TUNE: поддиапазон %d вне 2100..2700 МГц "
                              "или min >= max" % band)
    if cfg.get("relay_enabled"):
        led_ch = int(cfg.get("relay_led_channel", 0))
        if not 0 <= led_ch <= 16:
            errors.append("RELAY: канал LED должен быть 0..16")
    return errors


def render(cfg):
    lines = [HEADER]
    lines.append('-DMY_BINDING_PHRASE="%s"\n' % cfg["binding_phrase"].strip())

    if cfg.get("autotune_enabled"):
        value = "%d,%d,%d,%d,%d" % (
            int(cfg.get("autotune_channel", 7)),
            int(cfg.get("band1_min", 2400)),
            int(cfg.get("band1_max", 2480)),
            int(cfg.get("band2_min", 0)),
            int(cfg.get("band2_max", 0)),
        )
        lines.append('-DAUTO_TUNE="%s"\n' % value)

    if cfg.get("lock_rate_armed", True):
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

    return "".join(lines)


def write(repo_root, cfg):
    errors = validate(cfg)
    if errors:
        raise ValueError("\n".join(errors))
    path = super_defines_path(repo_root)
    with open(path, "w", encoding="utf-8") as f:
        f.write(render(cfg))
    return path
