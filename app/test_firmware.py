"""Synthetic ESP images; no PlatformIO, serial port, or network needed."""

import contextlib
import io
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from cryptography.exceptions import InvalidTag

import config_gen
from vault import Vault, VaultLocked

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "firmware" / "python"
FLASHER = ROOT / "flasher"
with patch.object(sys, "path", [str(TOOLS), str(FLASHER), *sys.path]):
    import UnifiedConfiguration as unified
    import private_firmware as private

cli = runpy.run_path(str(FLASHER / "milflasher.py"))
PRESETS = cli["PRESETS"]
PHRASE = "synthetic-test-phrase"
PASSWORD = "testing password only"
UID = bytes.fromhex(config_gen.binding_id(PHRASE))
MASK = [1, 2, 3, 4, 5, 6]


def generic_image(board, **options):
    marker = b"\xbe\xef\xca\xfe" + board["pio_env"].split("_via_")[0].upper().encode() + b"\0"
    if board["platform"] == "esp32":
        header = b"\xe9\x01".ljust(24, b"\0")
    else:
        header = b"\xe9\x02".ljust(4096, b"\0") + b"\xe9\x01".ljust(8, b"\0")
    image = io.BytesIO(header + struct.pack("<II", 0, len(marker)) + marker)
    defines = {"zarnitsa-mask": MASK, "domain": 0}
    if board.get("wired_rx"):
        defines.update({"wired-rx": True, "wifi-on-interval": -1})
    defines.update(options)
    with contextlib.chdir(ROOT / "firmware"):
        unified.doConfiguration(image, json.dumps(defines), board["target"], None, None, None)
    return image.getvalue()


class FirmwareTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.build = self.root / "firmware" / ".pio" / "build"
        self.out = self.root / "flasher" / "out"
        self.out.mkdir(parents=True)
        self.key = os.urandom(32)

    def prepare(self, preset):
        board = PRESETS[preset]
        folder = self.build / board["pio_env"]
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "firmware.bin").write_bytes(generic_image(board))
        if preset == "tx12":
            for name in private.BOOT_FILES:
                (folder / name).write_bytes(name.encode())
        return folder, self.out / (preset + ".znfw")

    def test_seal_subprocess_and_images(self):
        script = self.root / "flasher" / "milflasher.py"
        for name in ("milflasher.py", "private_firmware.py"):
            shutil.copy(FLASHER / name, script.parent)
        for preset, board in PRESETS.items():
            folder, path = self.prepare(preset)
            original = (folder / "firmware.bin").read_bytes()
            result = subprocess.run([sys.executable, str(script), "seal", preset],
                                    input=self.key + UID, capture_output=True,
                                    env=dict(os.environ, PYTHONPATH=str(TOOLS)))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout + result.stderr, b"")
            self.assertEqual((folder / "firmware.bin").read_bytes(), original)
            self.assertFalse(list(self.root.rglob("*.gz")))
            self.assertFalse(list(self.out.glob("*.bin")))
            if os.name == "posix":
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)
            encrypted = path.read_bytes()
            private.seal(path, board, folder, self.key, UID)
            start = len(private.MAGIC)
            self.assertNotEqual(encrypted[start:start + 12], path.read_bytes()[start:start + 12])
            shutil.rmtree(folder)
            files = private.unseal(path, board, self.key)
            image = files["firmware.bin"]
            if preset == "tx12":
                for name in private.BOOT_FILES:
                    self.assertEqual(files[name], name.encode())
            for value in (self.key, UID, PHRASE.encode()):
                self.assertNotIn(value, image)
                self.assertNotIn(value, encrypted)
            self.assertNotIn(b'"uid"', encrypted)
            offset = unified.findFirmwareEnd(io.BytesIO(original)) + 144
            self.assertEqual(original[:offset], image[:offset])
            self.assertEqual(original[offset + 512:], image[offset + 512:])
            opts = json.loads(image[offset:offset + 512].rstrip(b"\0"))
            self.assertNotIn("zarnitsa-mask", opts)
            self.assertTrue(opts["uid-obf"])
            self.assertEqual(bytes(u ^ m for u, m in zip(opts["uid"], MASK)), UID)

    def test_pair_secret_stays_off_both_boards(self):
        vault = Vault(self.root / "vault.dat")
        vault.create(PASSWORD)
        vault.add_key("pair", PHRASE)
        secret = bytes.fromhex(vault._keys[0]["pair_secret"])
        uid = vault.binding_uid("pair")
        for preset, board in PRESETS.items():
            folder, path = self.prepare(preset)
            key = vault.firmware_key("pair", preset)
            private.seal(path, board, folder, key, uid)
            image = private.unseal(path, board, key)["firmware.bin"]
            for value in (secret, secret.hex().encode(), PHRASE.encode(), key):
                self.assertNotIn(value, image)
            offset = unified.findFirmwareEnd(io.BytesIO(image)) + 144
            opts = json.loads(image[offset:offset + 512].rstrip(b"\0"))
            self.assertEqual(bytes(u ^ m for u, m in zip(opts["uid"], MASK)), uid)

    def test_pair_board_vault_and_corruption_rejected_before_io(self):
        vault = Vault(self.root / "vault.dat")
        vault.create(PASSWORD)
        vault.add_key("pair", PHRASE)
        vault.add_key("second", PHRASE)
        key = vault.firmware_key("pair", "tx12")
        folder, path = self.prepare("tx12")
        board = PRESETS["tx12"]
        private.seal(path, board, folder, key, UID)
        blob = path.read_bytes()
        with self.assertRaises(InvalidTag):
            private.unseal(path, PRESETS["sb_nano"], key)
        wrong = [vault.firmware_key("second", "tx12"), vault.firmware_key("pair", "sb_nano")]
        vault.lock()
        with self.assertRaises(VaultLocked):
            vault.firmware_key("pair", "tx12")
        vault.open(PASSWORD)
        self.assertEqual(vault.firmware_key("pair", "tx12"), key)
        vault.delete_key(0)
        vault.add_key("pair", "changed phrase")
        wrong.append(vault.firmware_key("pair", "tx12"))
        vault.change_passphrase(PASSWORD)
        wrong.append(vault.firmware_key("pair", "tx12"))
        (self.out / "tx12.bin").write_bytes(b"stale")
        cases = [(k, blob) for k in wrong] + [(key, blob[:16]), (key, blob[:-1])]
        for index in (0, 6, 42, len(blob) - 1):
            cases.append((key, blob[:index] + bytes([blob[index] ^ 1]) + blob[index + 1:]))
        for material, data in cases:
            path.write_bytes(data)
            args = SimpleNamespace(action="flash-private", preset="tx12", wifi=False)
            with (patch.object(sys, "stdin", SimpleNamespace(buffer=io.BytesIO(material))),
                  patch.object(private, "_uart") as uart,
                  self.assertRaises(SystemExit) as error):
                private.process(args, board, folder, self.out, cli["uart_args"])
            self.assertEqual(error.exception.code, 3)
            uart.assert_not_called()

    def test_reject_bad_generic_or_failed_commit(self):
        folder, path = self.prepare("tx12")
        board = PRESETS["tx12"]
        private.seal(path, board, folder, self.key, UID)
        blob = path.read_bytes()
        with patch("os.replace", side_effect=OSError), self.assertRaises(OSError):
            private.seal(path, board, folder, self.key, UID)
        for bad in (generic_image(board, uid=[1] * 6), generic_image(board, pad="x" * 435),
                    generic_image(PRESETS["sb_nano"]), generic_image(board)[:-512]):
            (folder / "firmware.bin").write_bytes(bad)
            with self.assertRaises(ValueError):
                private.seal(path, board, folder, self.key, UID)
        self.assertEqual(path.read_bytes(), blob)
        self.assertEqual(list(self.out.iterdir()), [path])

    def test_reject_wifi_before_build_or_decryption(self):
        for action, preset in (("all", "sb_nano"), ("flash", "sb_nano"),
                               ("flash-private", "tx12"), ("flash-private", "sb_nano")):
            with (patch.object(sys, "argv", ["milflasher", action, preset, "--wifi"]),
                  contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error):
                cli["main"]()
            self.assertEqual(error.exception.code, 2)

    def test_reject_wireless_nano_including_old_authenticated_container(self):
        board = PRESETS["sb_nano"]
        folder, path = self.prepare("sb_nano")
        previous = dict(board, wired_rx=False)
        (folder / "firmware.bin").write_bytes(generic_image(previous))
        private.seal(path, previous, folder, self.key, UID)
        with self.assertRaises(InvalidTag):
            private.unseal(path, board, self.key)
        with self.assertRaises(ValueError):
            private.seal(path, board, folder, self.key, UID)
        with (contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit)):
            cli["check_wired_image"]("sb_nano", '{"wifi-on-interval":-1}')

    def test_uart_real_esptool_parser_stops_before_connection(self):
        try:
            import esptool
        except ImportError:
            self.skipTest("requires flasher/requirements.txt")
        parse = esptool.AddrFilenamePairAction.__call__
        seen = {}

        def capture(action, parser, namespace, values, option_string=None):
            parse(action, parser, namespace, values, option_string)
            for address, stream in namespace.addr_filename:
                self.assertIsInstance(stream, io.BytesIO)
                seen[address] = stream.getvalue()

        for preset, board in PRESETS.items():
            folder, path = self.prepare(preset)
            private.seal(path, board, folder, self.key, UID)
            files = private.unseal(path, board, self.key)
            args = SimpleNamespace(preset=preset, port="COM1", erase=True)
            seen.clear()
            with (patch.object(esptool.AddrFilenamePairAction, "__call__", capture),
                  patch.object(esptool, "get_default_connected_device", side_effect=ConnectionError),
                  contextlib.redirect_stdout(io.StringIO()), self.assertRaises(ConnectionError)):
                private._uart(args, files, cli["uart_args"])
            self.assertFalse(hasattr(esptool, "open"))
            self.assertEqual(seen[0x10000 if preset == "tx12" else 0], files["firmware.bin"])
            if preset == "tx12":
                for address, name in zip((0x1000, 0x8000, 0xe000), private.BOOT_FILES):
                    self.assertEqual(seen[address], files[name])
