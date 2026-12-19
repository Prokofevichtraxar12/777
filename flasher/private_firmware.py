"""Одноразовый процесс приложения. Ни один открытый образ не пишется на диск."""

import gzip
import io
import ipaddress
import json
import os
from pathlib import Path
import secrets
import struct
import sys
import tempfile

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

from UnifiedConfiguration import findFirmwareEnd
from pair_check import EXPECTATION, profile, unpack_expectation

MAGIC = b"ZNFW\x01"
MAX_SIZE = 8 * 1024 * 1024
BOOT_FILES = ("bootloader.bin", "partitions.bin", "boot_app0.bin")


def _read(path):
    with path.open("rb") as f:
        data = f.read(MAX_SIZE + 1)
    if not 0 < len(data) <= MAX_SIZE:
        raise ValueError("Некорректный размер файла")
    return data


def _personalize(image, board, uid):
    end = findFirmwareEnd(io.BytesIO(image))
    offset = end + 128 + 16
    target = board["pio_env"].split("_via_")[0].upper().encode()
    if (offset + 512 + 2048 > len(image)
            or b"\xbe\xef\xca\xfe" + target + b"\0" not in image[:end]
            or image[end:end + 128].rstrip(b"\0") != board["description"].encode()):
        raise ValueError("Неверная плата или неполный образ")
    options = json.loads(image[offset:offset + 512].rstrip(b"\0"))
    mask = options.pop("zarnitsa-mask")
    if (len(uid) != 6 or not isinstance(mask, list) or len(mask) != 6
            or any(type(b) is not int or not 0 <= b <= 255 for b in mask)
            or options.keys() & {"uid", "uid-obf", "wifi-ssid", "wifi-password"}):
        raise ValueError("Нужен неперсонализированный образ")
    options["uid"] = [u ^ m for u, m in zip(uid, mask)]
    options["uid-obf"] = True  # Совместимость с options.cpp, не шифрование.
    options["flash-discriminator"] = secrets.randbelow(2**32 - 1) + 1
    encoded = json.dumps(options, separators=(",", ":")).encode()
    if len(encoded) >= 512:
        raise ValueError("Слишком большой блок параметров")
    return image[:offset] + encoded.ljust(512, b"\0") + image[offset + 512:]


def _names(board):
    return ("firmware.bin",) + (BOOT_FILES if board["platform"] == "esp32" else ())


def _aad(board):
    return MAGIC + board["target"].encode()


def seal(path, board, build_dir, key, uid, expected=None):
    parts = []
    for name in _names(board):
        data = _read(build_dir / name)
        if name == "firmware.bin":
            data = _personalize(data, board, uid)
            if expected is not None:
                profile(board, data, expected)
        parts.extend((struct.pack(">I", len(data)), data))
    nonce = os.urandom(12)
    ciphertext = AESGCM(key).encrypt(nonce, b"".join(parts), _aad(board))
    blob = MAGIC + nonce + ciphertext
    if len(blob) > MAX_SIZE:
        raise ValueError("Превышен размер контейнера")
    path.parent.mkdir(exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(blob)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    finally:
        Path(tmp).unlink(missing_ok=True)


def _write_private(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    finally:
        Path(tmp).unlink(missing_ok=True)


def export_flashable(path, board, key, folder, name):
    """Персонализированный образ для веб-страницы: .bin и сжатый .bin.gz, без распаковки."""
    image = unseal(Path(path), board, key)["firmware.bin"]
    folder = Path(folder)
    _write_private(folder / (name + ".bin"), image)
    _write_private(folder / (name + ".bin.gz"), gzip.compress(image, compresslevel=9))


def unseal(path, board, key):
    blob = _read(path)
    start = len(MAGIC)
    if not blob.startswith(MAGIC) or len(blob) < start + 12 + 16:
        raise InvalidTag
    # One tag covers the application, boot files, lengths and hardware target.
    plain = AESGCM(key).decrypt(blob[start:start + 12], blob[start + 12:], _aad(board))
    files = {}
    pos = 0
    for name in _names(board):
        size, = struct.unpack_from(">I", plain, pos)
        pos += 4
        if not size or pos + size > len(plain):
            raise ValueError("Неполный образ")
        files[name] = plain[pos:pos + size]
        pos += size
    if pos != len(plain):
        raise ValueError("Лишние данные")
    return files


def _uart(args, files, uart_args):
    import esptool

    if (esptool.__version__ != "4.10.0" or args.port.startswith(("@", "-"))
            or "://" in args.port):
        raise ValueError("Проверьте порт и версию esptool")

    # esptool 4.10.0's AddrFilenamePairAction expects seekable files by name.
    # Resolve only these virtual names in this subprocess; never patch builtins
    # or fall back to the filesystem or an external executable.
    def open_image(name, mode):
        if mode != "rb" or name not in files:
            raise OSError("Неизвестный файл")
        stream = io.BytesIO(files[name])
        stream.name = name
        return stream

    cmd = uart_args(args.preset, args.port, args.erase, "firmware.bin", "")
    esptool.open = open_image
    try:
        esptool.main(cmd)
    finally:
        del esptool.open


def _wifi(address, board, image):
    import requests

    ip = ipaddress.IPv4Address(address)
    if board["platform"] == "esp8266":
        image = gzip.compress(image, compresslevel=9)
    fields = {"data": ("firmware.bin", image, "application/octet-stream")}
    with requests.Session() as session:
        session.trust_env = False
        # ESP8285 accepts gzip without checking its embedded target. Catch a
        # wrong access point before POST; HTTP cannot authenticate the device.
        info = session.get(f"http://{ip}/config", timeout=10, allow_redirects=False)
        if info.status_code != 200:
            raise ValueError("Не удалось проверить плату")
        settings = info.json()["settings"]
        if (settings.get("product_name") != board["description"]
                or settings.get("target") != board["pio_env"].split("_via_")[0].upper()):
            raise ValueError("Другая плата")
        response = session.post(f"http://{ip}/update", files=fields, timeout=120,
                                headers={"X-FileSize": str(len(image))}, allow_redirects=False)
        if response.status_code != 200 or response.json().get("status") != "ok":
            raise ValueError("Устройство не подтвердило обновление")


def process(args, board, build_dir, out_dir, uart_args):
    path = Path(out_dir) / (args.preset + ".znfw")
    sealing = args.action == "seal"
    prefix = 38 if sealing else 32
    material = sys.stdin.buffer.read(prefix + EXPECTATION.size + 1)
    if len(material) != prefix + EXPECTATION.size:
        raise SystemExit(2)
    expected = unpack_expectation(material[prefix:])
    if sealing:
        try:
            seal(path, board, Path(build_dir), material[:32], material[32:38], expected)
        except (ValueError, TypeError, KeyError, struct.error):
            raise SystemExit(4) from None
        return
    try:
        files = unseal(path, board, material[:32])
    except (InvalidTag, OSError, ValueError, struct.error):
        raise SystemExit(3) from None
    # Validate the actual bytes we are about to send, including on standalone
    # writes and when a file has changed since a successful pair preflight.
    try:
        profile(board, files["firmware.bin"], expected)
    except (ValueError, TypeError, KeyError, struct.error):
        raise SystemExit(4) from None
    if args.wifi:
        _wifi(args.address, board, files["firmware.bin"])
    else:
        _uart(args, files, uart_args)
