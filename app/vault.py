"""Зашифрованное хранилище ключей биндинга.

AES-256-GCM + scrypt. Старые файлы MILV открываются с PBKDF2 до смены
пароля. Соль хранится в файле и не является привязкой к компьютеру.
"""

import json
import os
import tempfile
import time

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.hkdf import HKDF
from cryptography.hazmat.primitives.kdf.pbkdf2 import PBKDF2HMAC
from cryptography.hazmat.primitives.kdf.scrypt import Scrypt
from cryptography.exceptions import InvalidTag

LEGACY_MAGIC = b"MILV"
MAGIC = b"ZNV2"
INNER_MAGIC = "MILVAULT1"
PBKDF2_ROUNDS = 300_000


class VaultError(Exception):
    pass


class VaultLocked(VaultError):
    pass


def _derive_key(passphrase, salt, magic):
    if magic == LEGACY_MAGIC:
        kdf = PBKDF2HMAC(algorithm=hashes.SHA256(), length=32,
                         salt=salt, iterations=PBKDF2_ROUNDS)
    else:
        kdf = Scrypt(salt=salt, length=32, n=2**17, r=8, p=1)
    return kdf.derive(passphrase.encode("utf-8"))


class Vault:
    def __init__(self, path):
        self.path = path
        self.lock()

    @property
    def is_open(self):
        return self._raw_key is not None

    def exists(self):
        return os.path.isfile(self.path)

    def create(self, passphrase):
        if self.exists():
            raise VaultError("Хранилище уже существует")
        self._save_new_format(passphrase, [], create=True)

    def open(self, passphrase):
        self.lock()
        if not self.exists():
            raise VaultError("Хранилище не создано")
        with open(self.path, "rb") as f:
            blob = f.read()
        magic = blob[:4]
        if len(blob) < 4 + 16 + 12 + 16 or magic not in (MAGIC, LEGACY_MAGIC):
            raise VaultError("Неизвестный формат или повреждённое хранилище")
        salt, nonce, ct = blob[4:20], blob[20:32], blob[32:]
        raw_key = _derive_key(passphrase, salt, magic)
        try:
            aad = blob[:20] if magic == MAGIC else None
            plain = json.loads(AESGCM(raw_key).decrypt(nonce, ct, aad))
        except (InvalidTag, ValueError, RecursionError):
            raise VaultError("Неверная парольная фраза или повреждённый файл") from None
        if (not isinstance(plain, dict) or plain.get("magic") != INNER_MAGIC
                or not isinstance(plain.get("keys"), list)):
            raise VaultError("Хранилище повреждено")
        # Both the selector and the flasher use the label as a unique key.
        # Validate the complete list before exposing any record to the UI.
        labels = set()
        for record in plain["keys"]:
            if (not isinstance(record, dict)
                    or not isinstance(record.get("label"), str) or not record["label"]
                    or not isinstance(record.get("phrase"), str) or not record["phrase"]
                    or record["label"] in labels or type(record.get("created")) is not int):
                raise VaultError("Некорректная или повторяющаяся запись в хранилище")
            try:
                time.localtime(record["created"])
                record["label"].encode("utf-8")
                record["phrase"].encode("utf-8")
            except (OSError, ValueError, OverflowError):
                raise VaultError("Некорректная запись в хранилище") from None
            labels.add(record["label"])
        self._magic = magic
        self._salt = salt
        self._raw_key = raw_key
        self._keys = plain["keys"]

    def lock(self):
        self.revision = object()
        self._magic = None
        self._raw_key = None
        self._salt = None
        self._keys = []

    @property
    def legacy(self):
        return self._magic == LEGACY_MAGIC

    def _save_new_format(self, passphrase, keys, create=False):
        if len(passphrase.strip()) < 12:
            raise VaultError("Новый пароль: минимум 12 символов")
        salt = os.urandom(16)
        self._save(keys, MAGIC, salt, _derive_key(passphrase, salt, MAGIC), create)

    def _save(self, keys, magic, salt, key, create=False):
        header = magic + salt
        nonce = os.urandom(12)
        plain = json.dumps({"magic": INNER_MAGIC, "keys": keys}).encode("utf-8")
        ct = AESGCM(key).encrypt(nonce, plain, header if magic == MAGIC else None)
        # Commit only a complete ciphertext, with owner-only permissions on POSIX.
        fd, tmp = tempfile.mkstemp(dir=os.path.dirname(os.path.abspath(self.path)))
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(header + nonce + ct)
                f.flush()
                os.fsync(f.fileno())
            if create:
                os.link(tmp, self.path)  # never overwrite an existing vault
            else:
                os.replace(tmp, self.path)
        finally:
            try:
                os.unlink(tmp)
            except FileNotFoundError:
                pass
        self.revision = object()
        self._magic, self._salt, self._raw_key, self._keys = magic, salt, key, keys

    def _require_open(self):
        if not self.is_open:
            raise VaultLocked("Хранилище закрыто")

    def keys(self):
        self._require_open()
        return [k.copy() for k in self._keys]

    def firmware_key(self, label, preset):
        """Отдельный ключ платы и записи, не зависящий от короткого UID."""
        self._require_open()
        for record in self._keys:
            if record["label"] == label:
                context = json.dumps([preset, label, record["phrase"]]).encode()
                return HKDF(algorithm=hashes.SHA256(), length=32, salt=self._salt,
                            info=b"Zarnitsa/firmware/v1\0" + context).derive(self._raw_key)
        raise VaultError("Выбранная пара не найдена")

    def add_key(self, label, phrase):
        self._require_open()
        if not label or not phrase:
            raise VaultError("Нужны название и фраза")
        if phrase in label:
            raise VaultError("Название не должно содержать фразу")
        if any(k["label"] == label for k in self._keys):
            raise VaultError("Это название уже занято")
        keys = self._keys + [{
            "label": label,
            "phrase": phrase,
            "created": int(time.time()),
        }]
        self._save(keys, self._magic, self._salt, self._raw_key)

    def delete_key(self, index):
        self._require_open()
        keys = self._keys.copy()
        del keys[index]
        self._save(keys, self._magic, self._salt, self._raw_key)

    def change_passphrase(self, new_passphrase):
        self._require_open()
        self._save_new_format(new_passphrase, self._keys)
