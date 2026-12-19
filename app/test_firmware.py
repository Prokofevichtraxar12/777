"""Synthetic ESP images; no PlatformIO, serial port, or network needed."""

import contextlib
import gzip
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
from unittest.mock import Mock, patch

from cryptography.exceptions import InvalidTag

import config_gen
from devices import TRANSMITTERS, RECEIVERS
from diagnostics import build_expectation, radio_settings
from vault import Vault, VaultLocked

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "firmware" / "python"
FLASHER = ROOT / "flasher"
with patch.object(sys, "path", [str(TOOLS), str(FLASHER), *sys.path]):
    import UnifiedConfiguration as unified
    import private_firmware as private
    import pair_check

cli = runpy.run_path(str(FLASHER / "milflasher.py"))
PRESETS = cli["PRESETS"]
PHRASE = "synthetic-test-phrase"
PASSWORD = "testing password only"
UID = bytes.fromhex(config_gen.binding_id(PHRASE))
MASK = [1, 2, 3, 4, 5, 6]
EXPECTED = build_expectation({})
SETTINGS, DIGEST = pair_check.unpack_expectation(EXPECTED)
TABLES = pair_check.BIND[50] + pair_check.RATE_TABLE + pair_check.grid_table(96)
PLAIN = pair_check.PLAIN_REVISION
SNAPSHOT = pair_check.SNAPSHOT_REVISION


def generic_image(board, tables=b"", bare_name=None, **options):
    marker = b"\xbe\xef\xca\xfe" + board["pio_env"].split("_via_")[0].upper().encode() + b"\0"
    marker += tables
    if board["platform"] == "esp32":
        header = b"\xe9\x01".ljust(24, b"\0")
    else:
        header = b"\xe9\x02".ljust(4096, b"\0") + b"\xe9\x01".ljust(8, b"\0")
    image = io.BytesIO(header + struct.pack("<II", 0, len(marker)) + marker)
    defines = {"zarnitsa-mask": MASK, "domain": 0, **options}
    if bare_name is not None:
        unified.appendToFirmware(image, "Unified", bare_name, json.dumps(defines), None, None, None)
    else:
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

    def prepare(self, preset, **options):
        board = PRESETS[preset]
        folder = self.build / board["pio_env"]
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "firmware.bin").write_bytes(generic_image(board, **options))
        if board["platform"] == "esp32":
            for name in private.BOOT_FILES:
                (folder / name).write_bytes(name.encode())
        return folder, self.out / (preset + ".znfw")

    def test_profile_rejects_old_or_mixed_codecs_and_working_only_bind(self):
        board = PRESETS["tx12"]
        for revision, mask in ((PLAIN, 0), (SNAPSHOT, 128)):
            settings = [*SETTINGS[:-1], mask]
            for number in range(3, max(PLAIN, SNAPSHOT) + 1):
                link = [number, 96, *settings, "abcdef"]
                image = generic_image(board, TABLES, **{"zn-link": link})
                if number == revision:
                    self.assertEqual(pair_check.profile(board, image), link)
                else:
                    with self.subTest(number=number, mask=mask), self.assertRaises(ValueError):
                        pair_check.profile(board, image)
        self.assertEqual(set(pair_check.BIND), set(config_gen.BIND_RATES))
        link = [PLAIN, 96, *SETTINGS, "abcdef"]
        link[9] = 3
        image = generic_image(board, pair_check.RATES[3] + TABLES, **{"zn-link": link})
        with self.assertRaises(ValueError):
            pair_check.profile(board, image)

    def test_configure_and_verify_all_four_pairs(self):
        # Simulate only the compiler. Exercise the real configuration subprocess,
        # board layouts, sealing and local preflight without invoking PlatformIO.
        build = cli["build"]
        run = cli["run"]
        keys = {name: os.urandom(32) for name in PRESETS}
        for name, board in PRESETS.items():
            lua_name = "Test_1" if name in TRANSMITTERS else "Unified"
            folder, path = self.prepare(name, tables=TABLES, bare_name=lua_name,
                                        **{"zn-link": [PLAIN, 96, *SETTINGS, "abcdef"], "zn-config": DIGEST})

            def run_without_compiler(cmd, **kwargs):
                if cmd[0] == "stub":
                    self.assertEqual(cmd[1:], ["run", "-e", board["pio_env"]])
                    return
                run(cmd, **kwargs)

            with (patch.dict(build.__globals__, run=run_without_compiler, find_pio=lambda: "stub",
                             build_dir=lambda _: str(folder), OUT_DIR=str(self.out)),
                  patch.object(sys, "path", sys.path.copy()), contextlib.redirect_stdout(io.StringIO())):
                image = Path(build(name, generic=True)).read_bytes()
            start = unified.findFirmwareEnd(io.BytesIO(image)) + 128
            actual_name = image[start:start + 16].rstrip(b"\0")
            if name in TRANSMITTERS:
                self.assertEqual(actual_name, lua_name.encode())
            else:
                self.assertNotIn(actual_name, (b"Unified", b""))
            private.seal(path, board, folder, keys[name], UID)
        self.assertFalse(list(self.out.glob("*.bin")))
        with patch.dict(sys.modules, private_firmware=private):
            for tx in TRANSMITTERS:
                for rx in RECEIVERS:
                    with self.subTest(tx=tx, rx=rx):
                        pair_check.verify_pair(tx, rx, PRESETS, self.out, keys[tx] + keys[rx],
                                               (SETTINGS, DIGEST))

    def test_preflight_checks_both_containers_without_flash_or_plaintext(self):
        script = self.root / "flasher" / "milflasher.py"
        for name in ("milflasher.py", "private_firmware.py", "pair_check.py"):
            shutil.copy(FLASHER / name, script.parent)
        cfg = dict(binding_rate=44, fast_mask=2)
        settings, digest = pair_check.unpack_expectation(build_expectation(cfg))
        tables = pair_check.BIND[44] + pair_check.RATE_TABLE + pair_check.grid_table(96)
        keys = {"micro1w": self.key, "bf_nano": os.urandom(32)}

        def image(name, version="abcdef", data=tables, bind=44, fast=2, revision=PLAIN):
            link = [revision, 96, *settings[:7], bind, *settings[8:11], fast, version]
            folder, path = self.prepare(name, tables=data, **{"zn-link": link, "zn-config": digest})
            private.seal(path, PRESETS[name], folder, keys[name], UID)

        def verify(code, material):
            result = subprocess.run([sys.executable, str(script), "verify-pair", "micro1w",
                                     "--receiver", "bf_nano"], input=material, capture_output=True,
                                    env=dict(os.environ, PYTHONPATH=str(TOOLS)))
            self.assertEqual(result.returncode, code, result.stderr)
            self.assertEqual(result.stdout + result.stderr, b"")
            self.assertFalse(list(self.out.glob("*.bin")))

        material = b"".join(keys.values()) + build_expectation(cfg)
        image("micro1w")
        verify(3, material)  # missing receiver
        image("bf_nano")
        verify(0, material)
        verify(3, os.urandom(32) + material[32:])
        for changes in (dict(callsign="Other"), dict(disconnect_sec=30), dict(relay_enabled=True),
                        dict(txpower_enabled=True, txpower_p1=10, txpower_p2=25)):
            changed = dict(cfg, **changes)
            self.assertEqual(settings, radio_settings(changed))
            verify(4, material[:64] + build_expectation(changed))
        image("bf_nano", fast=1)
        verify(4, material)
        image("bf_nano", version="older")
        verify(4, material)
        image("bf_nano", data=tables[:4] + b"\xff" + tables[5:])  # wrong Bind SF
        verify(4, material)
        image("bf_nano", data=pair_check.BIND[50] + tables[20:], bind=50)
        verify(4, material)  # valid images with different bind rates
        image("bf_nano", data=tables[20:])
        verify(4, material)  # 44 Hz inside the working table is not a Bind record
        image("micro1w", revision=PLAIN - 2)
        image("bf_nano", revision=PLAIN - 2)
        verify(4, material)  # Matching each other does not make old images current.

    def test_seal_subprocess_and_images(self):
        script = self.root / "flasher" / "milflasher.py"
        for name in ("milflasher.py", "private_firmware.py", "pair_check.py"):
            shutil.copy(FLASHER / name, script.parent)
        for preset, board in PRESETS.items():
            folder, path = self.prepare(preset, tables=TABLES,
                                        **{"zn-link": [PLAIN, 96, *SETTINGS, "abcdef"], "zn-config": DIGEST})
            original = (folder / "firmware.bin").read_bytes()
            result = subprocess.run([sys.executable, str(script), "seal", preset],
                                    input=self.key + UID + EXPECTED, capture_output=True,
                                    env=dict(os.environ, PYTHONPATH=str(TOOLS)))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout + result.stderr, b"")
            self.assertEqual((folder / "firmware.bin").read_bytes(), original)
            self.assertFalse(list(self.root.rglob("*.gz")))
            self.assertFalse(list(self.out.glob("*.bin")))
            if os.name == "posix":
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)
            encrypted = path.read_bytes()
            result = subprocess.run([sys.executable, str(script), "seal", preset],
                                    input=self.key + UID + build_expectation(dict(disconnect_sec=45)),
                                    capture_output=True, env=dict(os.environ, PYTHONPATH=str(TOOLS)))
            self.assertEqual(result.returncode, 4)
            self.assertEqual(path.read_bytes(), encrypted)
            private.seal(path, board, folder, self.key, UID)
            start = len(private.MAGIC)
            self.assertNotEqual(encrypted[start:start + 12], path.read_bytes()[start:start + 12])
            shutil.rmtree(folder)
            files = private.unseal(path, board, self.key)
            image = files["firmware.bin"]
            if board["platform"] == "esp32":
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
            self.assertNotIn("air-key", opts)
            self.assertNotIn(b"air-key", image)
            self.assertEqual(bytes(u ^ m for u, m in zip(opts["uid"], MASK)), UID)

    def test_nano_profiles_cannot_be_interchanged(self):
        speed, beta = PRESETS["sb_nano"], PRESETS["bf_nano"]
        self.assertNotEqual(speed["pio_env"], beta["pio_env"])
        folder, path = self.prepare("bf_nano")
        private.seal(path, beta, folder, self.key, UID)
        with self.assertRaises(InvalidTag):
            private.unseal(path, speed, self.key)
        with self.assertRaises(ValueError):
            private.seal(path, speed, folder, self.key, UID)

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
        with self.assertRaises(InvalidTag):
            private.unseal(path, PRESETS["micro1w"], key)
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
            with (patch.object(sys, "stdin", SimpleNamespace(buffer=io.BytesIO(material + EXPECTED))),
                  patch.object(private, "_uart") as uart, patch.object(private, "_wifi") as wifi,
                  self.assertRaises(SystemExit) as error):
                private.process(args, board, folder, self.out, cli["uart_args"])
            self.assertEqual(error.exception.code, 3)
            uart.assert_not_called()
            wifi.assert_not_called()

    def test_standalone_write_checks_current_image_before_any_io(self):
        board = PRESETS["tx12"]
        for revision, digest, expected, code in (
            (PLAIN - 2, DIGEST, EXPECTED, 4), (SNAPSHOT, DIGEST, EXPECTED, 4), (PLAIN, None, EXPECTED, 4),
            (PLAIN, DIGEST, build_expectation(dict(binding_rate=44)), 4),
            (PLAIN, DIGEST, build_expectation(dict(relay_enabled=True)), 4),
            (PLAIN, DIGEST, b"", 2), (PLAIN, DIGEST, EXPECTED, 0),
        ):
            folder, path = self.prepare("tx12", tables=TABLES,
                                        **{"zn-link": [revision, 96, *SETTINGS, "abcdef"], "zn-config": digest})
            private.seal(path, board, folder, self.key, UID)
            for wireless in (False, True):
                args = SimpleNamespace(action="flash-private", preset="tx12", wifi=wireless,
                                       address="10.0.0.1")
                with (self.subTest(revision=revision, code=code, wireless=wireless),
                      patch.object(sys, "stdin", SimpleNamespace(buffer=io.BytesIO(self.key + expected))),
                      patch.object(private, "_uart") as uart, patch.object(private, "_wifi") as wifi):
                    if code:
                        with self.assertRaises(SystemExit) as error:
                            private.process(args, board, folder, self.out, cli["uart_args"])
                        self.assertEqual(error.exception.code, code)
                    else:
                        private.process(args, board, folder, self.out, cli["uart_args"])
                    self.assertEqual(uart.call_count, int(not code and not wireless))
                    self.assertEqual(wifi.call_count, int(not code and wireless))

    def test_reject_bad_generic_or_failed_commit(self):
        folder, path = self.prepare("tx12")
        board = PRESETS["tx12"]
        private.seal(path, board, folder, self.key, UID)
        blob = path.read_bytes()
        with patch("os.replace", side_effect=OSError), self.assertRaises(OSError):
            private.seal(path, board, folder, self.key, UID)
        for bad in (generic_image(board, uid=[1] * 6), generic_image(board, pad="x" * 435),
                    generic_image(PRESETS["sb_nano"]), generic_image(PRESETS["micro1w"]),
                    generic_image(board)[:-512]):
            (folder / "firmware.bin").write_bytes(bad)
            with self.assertRaises(ValueError):
                private.seal(path, board, folder, self.key, UID)
        self.assertEqual(path.read_bytes(), blob)
        self.assertEqual(list(self.out.iterdir()), [path])

    def test_cli_wifi_checks_product_before_upload_and_does_not_retry(self):
        flash = cli["flash_wifi"]
        for preset, other in (("bf_nano", "sb_nano"), ("sb_nano", "bf_nano"),
                              ("micro1w", "tx12"), ("tx12", "micro1w")):
            (self.out / (preset + ".bin")).write_bytes(b"synthetic image")
            (self.out / (preset + ".bin.gz")).write_bytes(gzip.compress(b"stale"))
            post = Mock(return_value={"status": "mismatch"})
            with (patch.dict(flash.__globals__, OUT_DIR=str(self.out), post_update=post),
                  patch("requests.get") as get, contextlib.redirect_stderr(io.StringIO()),
                  contextlib.redirect_stdout(io.StringIO())):
                get.return_value.status_code = 200
                for config in ({}, {"settings": {"product_name": PRESETS[other]["description"]}}):
                    get.return_value.json.return_value = config
                    with self.assertRaises(SystemExit):
                        flash(preset, "10.0.0.1", False)
                    post.assert_not_called()
                get.return_value.json.return_value = {"settings": {"product_name": PRESETS[preset]["description"]}}
                with self.assertRaises(SystemExit):
                    flash(preset, "10.0.0.1", False)
                post.assert_called_once()
                self.assertFalse(post.call_args.args[2])
                image = post.call_args.args[1]
                self.assertEqual(gzip.decompress(image) if preset in RECEIVERS else image,
                                 b"synthetic image")

    def test_wifi_in_memory_checks_target_and_never_forces(self):
        image = b"synthetic image"
        for preset, board in PRESETS.items():
            session = Mock()
            info = {"product_name": board["description"],
                    "target": board["pio_env"].split("_via_")[0].upper()}
            session.get.return_value.status_code = session.post.return_value.status_code = 200
            session.get.return_value.json.return_value = {"settings": info}
            session.post.return_value.json.return_value = {"status": "ok"}
            with patch("requests.Session") as factory:
                factory.return_value.__enter__.return_value = session
                private._wifi("10.0.0.1", board, image)
                post = session.post.call_args.kwargs
                data = post["files"]["data"][1]
                self.assertEqual(gzip.decompress(data) if board["platform"] == "esp8266" else data, image)
                self.assertFalse(session.trust_env)
                self.assertFalse(post["allow_redirects"])
                session.post.return_value.json.return_value = {"status": "mismatch"}
                with self.assertRaises(ValueError):
                    private._wifi("10.0.0.1", board, image)
                info["product_name"] = "wrong board"
                with self.assertRaises(ValueError):
                    private._wifi("10.0.0.1", board, image)
                self.assertEqual(session.post.call_count, 2)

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
            self.assertEqual(seen[0x10000 if board["platform"] == "esp32" else 0], files["firmware.bin"])
            if board["platform"] == "esp32":
                for address, name in zip((0x1000, 0x8000, 0xe000), private.BOOT_FILES):
                    self.assertEqual(seen[address], files[name])

    def test_export_writes_bin_and_keeps_gz_compressed(self):
        for preset, role in (("tx12", "tx"), ("sb_nano", "rx")):
            board = PRESETS[preset]
            folder, path = self.prepare(preset)
            private.seal(path, board, folder, self.key, UID)
            dest = self.root / "proshivka" / role
            private.export_flashable(path, board, self.key, dest, preset)
            image = private.unseal(path, board, self.key)["firmware.bin"]
            bin_path = dest / (preset + ".bin")
            gz_path = dest / (preset + ".bin.gz")
            self.assertEqual(bin_path.read_bytes(), image)
            self.assertEqual(bin_path.name.split(".")[-1], "bin")
            self.assertTrue(gz_path.read_bytes().startswith(b"\x1f\x8b"))
            self.assertEqual(gzip.decompress(gz_path.read_bytes()), image)
            self.assertEqual(gz_path.name.split(".")[-1], "gz")
            if os.name == "posix":
                self.assertEqual(bin_path.stat().st_mode & 0o777, 0o600)
                self.assertEqual(gz_path.stat().st_mode & 0o777, 0o600)
            with self.assertRaises(InvalidTag):
                private.export_flashable(path, board, os.urandom(32), dest / "nope", preset)
            self.assertFalse((dest / "nope").exists())
        self.assertFalse(list(self.out.glob("*.bin")) or list(self.out.glob("*.gz")))
