"""Генерация firmware/super_defines.txt из настроек приложения.

Сборка получает только открытые настройки. Персонализация идёт после неё.
"""

from contextlib import contextmanager, suppress
import hashlib
import os
import re
import stat
import tempfile

SUPER_DEFINES_NAME = "super_defines.txt"
GRID_MIN = 2100
GRID_MAX = 2700
SYNC_BIN = 12
RATES = {24: 10, 14: 11, 7: 12, 44: 9, 3: 12}
BIND_RATES = (50, 24, 14, 7, 44)  # 3 Hz is a working rate only.
TX_POWER_LIMIT = 32767  # TX_POWER parser accepts -INT16_MAX..INT16_MAX.
LEGACY_FAILSAFE_WARNING = (
    "Старый профиль запрашивает подмену каналов FAILSAFE. Она не поддерживается. "
    "Проверьте failsafe полётного контроллера без винтов и сохраните «Связь»."
)


def _subbands(low, high, narrow):
    # Match the compiled grid in kHz, including the gaps at its edges.
    first, step, channels = (2400400, 1000, 100) if narrow else (2103125, 6250, 96)
    return {ch * 24 // channels for ch in range(channels)
            if low * 1000 <= first + step * ch < high * 1000}

HEADER = (
    "### Зарница — сгенерировано автоматически, не редактируйте вручную.\n"
    "### Вне приложения прошивка не получит ключ из хранилища.\n"
)


def super_defines_path(repo_root):
    return os.path.join(repo_root, "firmware", SUPER_DEFINES_NAME)


def switch_assignments(cfg):
    """Known active switches, not arbitrary RC outputs or flight-controller modes."""
    used = {}
    for label, enabled, key, default in (
            ("CUSTOM_FREQ2" if cfg.get("dual_enabled") else "AUTO_TUNE",
             cfg.get("autotune_enabled", True), "autotune_channel", 17),
            ("RELAY", cfg.get("relay_enabled"), "relay_led_channel", 8),
            ("TX_POWER", cfg.get("txpower_enabled"), "txpower_channel", 12)):
        if enabled:
            ch = int(cfg.get(key, default))
            if 1 <= ch <= 16:
                used.setdefault(ch, []).append(label)
    return used


def fast_mask(cfg):
    mask = cfg.get("fast_mask", 0)
    if type(mask) is not int or not 0 <= mask <= 127 or bin(mask).count("1") > 4:
        raise ValueError("FAST_SWITCH: выберите до четырёх каналов CH6–12.")
    if type(cfg.get("snapshot", False)) is not bool or (cfg.get("snapshot") and mask):
        raise ValueError("SNAPSHOT заменяет Hybrid. Снимите флажки FAST_SWITCH.")
    return mask


def radio_plan(cfg):
    """Return effective AUTO_TUNE, base, and optional paired SWITCH settings."""
    if not cfg.get("autotune_enabled", True):
        return (0,) * 5, (0, 0), (0, 0, 0)
    ch = min(int(cfg.get("autotune_channel", 17)), 17)
    a = int(cfg.get("band1_min", GRID_MIN)), int(cfg.get("band1_max", GRID_MAX))
    b = int(cfg.get("band2_min", 0)), int(cfg.get("band2_max", 0))
    if cfg.get("dual_enabled"):
        return (17, *a, *b), a, (*b, 0 if ch == 17 else ch * 10)
    return (ch, *a, *b), (int(cfg.get("custom_min", 0)), int(cfg.get("custom_max", 0))), (0, 0, 0)


def validate(cfg):
    errors = validate_public(cfg)
    if not cfg.get("binding_phrase", "").strip():
        errors.append("Выберите ключ привязки в хранилище.")
    return errors


def validate_public(cfg):
    """Shared checks for the build and the read-only bench, without vault access."""
    errors = []
    try:
        fast_mask(cfg)
    except ValueError as exc:
        errors.append(str(exc))
    if cfg.get("dual_enabled") and not cfg.get("autotune_enabled", True):
        errors.append("CUSTOM_FREQ2: включите управление частотами.")
    bind = cfg.get("binding_rate", 50)
    if type(bind) is not int or bind not in BIND_RATES:
        errors.append("Скорость привязки: выберите 50, 44, 24, 14 или 7 Гц.")
    for ch, labels in switch_assignments(cfg).items():
        if cfg.get("snapshot") and ch == 9 and ("AUTO_TUNE" in labels or "CUSTOM_FREQ2" in labels):
            errors.append("SNAPSHOT: CH9 двухпозиционный. Выберите другой канал для управления частотами.")
        if not 6 <= ch <= 12 and ("AUTO_TUNE" in labels or "CUSTOM_FREQ2" in labels):
            errors.append(f"CH{ch}: для {', '.join(labels)} нужен свободный AUX "
                          "(CH1–4 — стики, CH5 — ARM, на RX передаются CH6–12).")
        if len(labels) > 1:
            errors.append(f"CH{ch}: конфликт {', '.join(labels)}. Выберите разные переключатели.")
    callsign = cfg.get("callsign", "").strip()
    if callsign and not re.fullmatch(r"[A-Za-z0-9_-]{1,16}", callsign):
        errors.append("Позывной: не более 16 символов. Допустимы латинские буквы, цифры, дефис и подчёркивание.")
    if not 0 <= int(cfg.get("disconnect_sec", 0)) <= 600:
        errors.append("DISCONNECT: задайте таймаут от 0 до 600 с.")
    if cfg.get("autotune_enabled", True):
        ch = int(cfg.get("autotune_channel", 17))
        if not 0 <= ch <= 32:
            errors.append("AUTO_TUNE: выберите CH6–12, 0 для базы или 17–32 для постоянного автоподбора.")
        bands = []
        for band in (1, 2):
            fmin = int(cfg.get("band%d_min" % band, GRID_MIN if band == 1 else 0))
            fmax = int(cfg.get("band%d_max" % band, GRID_MAX if band == 1 else 0))
            if (fmin == 0 and fmax == 0):
                if band == 1:
                    errors.append("AUTO_TUNE: задайте основную полосу.")
                continue
            if not GRID_MIN <= fmin < fmax <= GRID_MAX:
                errors.append(f"AUTO_TUNE: задайте полосу {band} в пределах {GRID_MIN}–{GRID_MAX} МГц. "
                              "Начальная частота должна быть ниже конечной.")
                continue
            bands.append((fmin, fmax))
        low, high = int(cfg.get("custom_min", 0)), int(cfg.get("custom_max", 0))
        narrow = all(2400 <= a < b <= 2500 for a, b in bands + [(low, high)] if a or b)
        subbands = {SYNC_BIN}
        for fmin, fmax in bands:
            bins = _subbands(fmin, fmax, narrow)
            if not bins:
                errors.append(f"AUTO_TUNE: нет центров каналов в полосе {fmin}–{fmax} МГц.")
            subbands.update(bins)
        if len(subbands) < 4:
            errors.append("AUTO_TUNE: выберите не менее 4 из 24 поддиапазонов вместе с SYNC.")
        if cfg.get("dual_enabled"):
            if not ch:
                errors.append("CUSTOM_FREQ2: выберите CH6–12 или 17 для постоянного чередования.")
            if low or high:
                errors.append("CUSTOM_FREQ2: задайте полосы 1 и 2. В обоих полях базы оставьте 0.")
            if len(bands) != 2 or max(a for a, _ in bands) < min(b for _, b in bands):
                errors.append("CUSTOM_FREQ2: нужны две непересекающиеся полосы.")
            elif any(len({SYNC_BIN} | _subbands(a, b, narrow)) < 4 for a, b in bands):
                errors.append("CUSTOM_FREQ2: каждой полосе нужны 4 поддиапазона вместе с SYNC.")
        if low or high:
            if not GRID_MIN <= low < high <= GRID_MAX:
                errors.append(f"CUSTOM_FREQ: укажите границы в пределах {GRID_MIN}–{GRID_MAX} МГц "
                              "или оставьте оба поля нулевыми.")
            elif len({SYNC_BIN} | _subbands(low, high, narrow)) < 4:
                errors.append("CUSTOM_FREQ: нужно не менее 4 поддиапазонов вместе с SYNC.")
    if cfg.get("relay_enabled"):
        led_ch = int(cfg.get("relay_led_channel", 8))
        if not 6 <= led_ch <= 12:
            errors.append("RELAY: выберите канал светодиода из диапазона CH6–12.")
        count, position = divmod(int(cfg.get("relay_led_pos", 31)), 10)
        if cfg.get("snapshot") and count != (2 if led_ch == 9 else 3):
            errors.append("SNAPSHOT: укажите для RELAY два положения на CH9, три на остальных AUX.")
        if not (1 <= count <= 9 and 1 <= position <= count):
            errors.append("RELAY: неверный код положения. Для трёх положений укажите 31, 32 или 33.")
        if int(cfg.get("relay_led_mode", 0)) not in (0, 1):
            errors.append("RELAY: для инверсии допустимы только 0 или 1.")
    if cfg.get("failsafe_enabled"):
        errors.append(LEGACY_FAILSAFE_WARNING)
    if cfg.get("txpower_enabled"):
        tp_ch = int(cfg.get("txpower_channel", 12))
        if not 6 <= tp_ch <= 16:
            errors.append("TX_POWER: выберите канал управления из диапазона CH6–16.")
        values = [int(cfg.get("txpower_p%d" % i, 0)) for i in range(1, 7)]
        used = values.index(0) if 0 in values else len(values)
        if used < 2:
            errors.append("TX_POWER: задайте как минимум два ненулевых значения подряд.")
        if any(values[used:]):
            errors.append("TX_POWER: после первого нуля все значения должны быть нулевыми.")
        if any(abs(value) > TX_POWER_LIMIT for value in values):
            errors.append(f"TX_POWER: укажите значение от −{TX_POWER_LIMIT} до {TX_POWER_LIMIT} мВт.")
    return errors


def binding_id(phrase):
    # Existing ExpressLRS identifier format; not a password hash.
    define = '-DMY_BINDING_PHRASE="%s"' % phrase.strip()
    return hashlib.md5(define.encode("utf-8"), usedforsecurity=False).hexdigest()[:12]


def render(cfg):
    lines = [HEADER]
    lines.append("-DZARNITSA_VAULT_BINDING\n")
    lines.append("-DBINDING_RATE=%d\n" % cfg.get("binding_rate", 50))
    # Сеансовый слой FHSS/CRC: после коннекта пара пересевает хоппинг и CRC
    # от случайного session nonce, при обрыве возвращается на UID-рендеву.
    lines.append("-DZARNITSA_SESSION_LINK\n")
    # Шифрование полезной нагрузки на сеансовом слое: AES-128-CTR от ключа
    # из UID+session nonce, включается только при подтверждении обеих сторон.
    lines.append("-DZARNITSA_AIR_CRYPTO\n")

    callsign = cfg.get("callsign", "").strip()
    if callsign:
        # Имя устройства в Lua; SSID точки доступа от него не зависит.
        lines.append('-DDEVICE_NAME="%s"\n' % callsign)
    else:
        lines.append("!-DDEVICE_NAME\n")

    plan, (low, high), (low2, high2, code) = radio_plan(cfg)
    if cfg.get("autotune_enabled", True):
        value = ",".join(map(str, plan))
        lines.append('-DAUTO_TUNE="%s"\n' % value)
        lines.append(f'-DCUSTOM_FREQ="{low},{high},0"\n' if low or high else '!-DCUSTOM_FREQ\n')
    else:
        lines.append("!-DAUTO_TUNE\n!-DCUSTOM_FREQ\n")
    lines.append(f'-DCUSTOM_FREQ2="{low2},{high2},0,{code}"\n' if low2 else '!-DCUSTOM_FREQ2\n')
    mask = fast_mask(cfg)
    lines.append(f"-DZN_FAST_MASK={mask}\n" if mask else "!-DZN_FAST_MASK\n")
    lines.append("-DZN_SNAPSHOT\n" if cfg.get("snapshot") else "!-DZN_SNAPSHOT\n")

    lines.append("-DLOCK_RATE_WHEN_ARMED\n")

    disconnect = int(cfg.get("disconnect_sec", 0))
    if disconnect > 0:
        lines.append("-DDISCONNECT_TIMEOUT_SEC=%d\n" % disconnect)
    else:
        lines.append("!-DDISCONNECT_TIMEOUT_SEC\n")

    if cfg.get("relay_enabled"):
        value = "0,0,0,%d,%d,%d" % (
            int(cfg.get("relay_led_channel", 8)),
            int(cfg.get("relay_led_pos", 31)),
            int(cfg.get("relay_led_mode", 0)),
        )
        lines.append('-DRELAY="%s"\n' % value)
    else:
        lines.append("!-DRELAY\n")

    lines.append("!-DFAILSAFE\n")

    if cfg.get("txpower_enabled"):
        parts = [str(int(cfg.get("txpower_channel", 12)))]
        parts += [str(int(cfg.get("txpower_p%d" % i, 0))) for i in range(1, 7)]
        lines.append('-DTX_POWER="%s"\n' % ",".join(parts))
    else:
        lines.append("!-DTX_POWER\n")

    return "".join(lines)


def write(repo_root, cfg):
    errors = validate(cfg)
    if errors:
        raise ValueError("\n".join(errors))
    path = super_defines_path(repo_root)
    atomic_write(path, render(cfg))
    return path


def atomic_write(path, text):
    """Never truncate the last saved configuration on an interrupted write."""
    atomic_update(path, lambda: text)


def atomic_update(path, render_update):
    """Reject a stale read-modify-write if another instance published first."""
    previous = _revision(path)
    text = render_update()
    if text is None:
        return
    with _staged(path, text) as tmp:
        if _revision(path) != previous:
            raise FileExistsError
        os.replace(tmp, path)


@contextmanager
def _staged(path, text):
    # A private sibling directory also excludes overlapping desktop writers.
    # Never reuse or recursively remove a directory left by another writer.
    directory = os.fspath(path) + ".saving"
    os.mkdir(directory, 0o700)
    try:
        fd, tmp = tempfile.mkstemp(dir=directory)
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as f:
                f.write(text)
                f.flush()
                os.fsync(f.fileno())
            yield tmp
        finally:
            with suppress(OSError):  # Cleanup must not turn a completed write into a failure.
                os.unlink(tmp)
    finally:
        with suppress(OSError):  # A failed rollback can leave the original here.
            os.rmdir(directory)


def _revision(path):
    try:
        info = os.lstat(path)
    except FileNotFoundError:
        return None
    if not stat.S_ISREG(info.st_mode):
        raise FileExistsError
    return info.st_dev, info.st_ino, info.st_mode, info.st_size, info.st_mtime_ns


class RecoveryError(OSError):
    """The original compiler profile could not be put back automatically."""


class LinkFiles:
    """Track only file revisions, never the user's settings or key material."""

    def __init__(self, repo_root, settings):
        self.flags = super_defines_path(repo_root)
        self.settings = settings
        self._flags = _revision(self.flags)
        self._settings = _revision(self.settings)

    def _check(self, flags):
        if _revision(self.flags) != flags or _revision(self.settings) != self._settings:
            raise FileExistsError

    def write(self, flags, settings=None):
        with _staged(self.flags, flags) as first:
            new_flags = _revision(first)
            if settings is None:  # Regenerate just the compiler profile before a build.
                self._check(self._flags)
                os.replace(first, self.flags)
            else:
                with _staged(self.settings, settings) as second:
                    new_settings = _revision(second)
                    self._publish(first, second, new_flags)
                    self._settings = new_settings
            self._flags = new_flags

    def _publish(self, first, second, new_flags):
        # Both writes and fsyncs have succeeded. Keep the original inode for
        # rollback without decoding or copying potentially private legacy data.
        self._check(self._flags)
        backup = None
        if self._flags is not None:
            backup = os.path.join(os.path.dirname(first), "original")
            os.link(self.flags, backup)
        try:
            self._check(self._flags)
            os.replace(first, self.flags)
            try:
                self._check(new_flags)
                os.replace(second, self.settings)
            except Exception:
                try:
                    # An intervening edit belongs to its author, not to us.
                    if _revision(self.flags) == new_flags:
                        if backup is None:
                            os.unlink(self.flags)
                        else:
                            os.replace(backup, self.flags)
                except OSError as exc:
                    backup = None  # Leave the recovery file in the private directory.
                    raise RecoveryError from exc
                raise
        finally:
            if backup is not None:
                with suppress(OSError):
                    os.unlink(backup)
