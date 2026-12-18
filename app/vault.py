"""Зашифрованное хранилище ключей биндинга.

AES-256-GCM, ключ выводится из парольной фразы через PBKDF2-HMAC-SHA256
(300k итераций) с солью, привязанной к машине: файл хранилища, украденный
вместе с паролем, на другом ПК не расшифруется.
"""

import json
import os
import platform
import subprocess
import time

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.pbkdf2 import PBKDF2HMAC

MAGIC = b"MILV"
INNER_MAGIC = "MILVAULT1"
PBKDF2_ROUNDS = 300_000


class VaultError(Exception):
    pass


class VaultLocked(VaultError):
    pass


def machine_id():
    """Стабильный идентификатор машины; пустая строка, если недоступен."""
    system = platform.system()
    try:
        if system == "Windows":
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,
                                r"SOFTWARE\Microsoft\Cryptography") as key:
                return winreg.QueryValueEx(key, "MachineGuid")[0]
        if system == "Linux":
            for path in ("/etc/machine-id", "/var/lib/dbus/machine-id"):
                if os.path.isfile(path):
                    with open(path) as f:
                        return f.read().strip()
        if system == "Darwin":
            out = subprocess.check_output(
                ["ioreg", "-rd1", "-c", "IOPlatformExpertDevice"], timeout=5)
            for line in out.decode(errors="ignore").splitlines():
                if "IOPlatformUUID" in line:
                    return line.split('"')[-2]
    except Exception:
        pass
    return ""


def _machine_salt():
    # Привязка к машине без хранения самого идентификатора в открытом виде.
    digest = hashes.Hash(hashes.SHA256())
    digest.update(machine_id().encode("utf-8"))
    return digest.finalize()[:8]


def _derive_key(passphrase, salt):
    kdf = PBKDF2HMAC(algorithm=hashes.SHA256(), length=32,
                     salt=salt, iterations=PBKDF2_ROUNDS)
    return kdf.derive(passphrase.encode("utf-8"))


class Vault:
    def __init__(self, path):
        self.path = path
        self._raw_key = None
        self._salt = None
        self._keys = []

    @property
    def is_open(self):
        return self._raw_key is not None

    def exists(self):
        return os.path.isfile(self.path)

    def create(self, passphrase):
        if not passphrase:
            raise VaultError("Пустая парольная фраза")
        self._salt = os.urandom(8) + _machine_salt()
        self._raw_key = _derive_key(passphrase, self._salt)
        self._keys = []
        self._flush()

    def open(self, passphrase):
        if not self.exists():
            raise VaultError("Хранилище не создано")
        with open(self.path, "rb") as f:
            blob = f.read()
        if len(blob) < 4 + 16 + 12 or blob[:4] != MAGIC:
            raise VaultError("Файл не является хранилищем MILStudio")
        salt, nonce, ct = blob[4:20], blob[20:32], blob[32:]
        raw_key = _derive_key(passphrase, salt)
        try:
            plain = json.loads(AESGCM(raw_key).decrypt(nonce, ct, None).decode("utf-8"))
        except Exception:
            raise VaultError("Неверная парольная фраза")
        if plain.get("magic") != INNER_MAGIC:
            raise VaultError("Хранилище повреждено")
        self._salt = salt
        self._raw_key = raw_key
        self._keys = plain.get("keys", [])

    def lock(self):
        self._raw_key = None
        self._salt = None
        self._keys = []

    def _flush(self):
        self._require_open()
        nonce = os.urandom(12)
        plain = json.dumps({"magic": INNER_MAGIC, "keys": self._keys}).encode("utf-8")
        ct = AESGCM(self._raw_key).encrypt(nonce, plain, None)
        with open(self.path, "wb") as f:
            f.write(MAGIC + self._salt + nonce + ct)

    def _require_open(self):
        if not self.is_open:
            raise VaultLocked("Хранилище закрыто")

    def keys(self):
        self._require_open()
        return list(self._keys)

    def add_key(self, label, phrase):
        self._require_open()
        if not label or not phrase:
            raise VaultError("Нужны название и фраза")
        self._keys.append({
            "label": label,
            "phrase": phrase,
            "created": int(time.time()),
        })
        self._flush()

    def delete_key(self, index):
        self._require_open()
        del self._keys[index]
        self._flush()

    def change_passphrase(self, new_passphrase):
        self._require_open()
        if not new_passphrase:
            raise VaultError("Пустая парольная фраза")
        self._salt = os.urandom(8) + _machine_salt()
        self._raw_key = _derive_key(new_passphrase, self._salt)
        self._flush()
