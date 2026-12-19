"""Offline regression tests. All identifiers and vault data are synthetic."""

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

from cryptography.hazmat.primitives.ciphers.aead import AESGCM

import backend
import config_gen
from vault import Vault, VaultError, VaultLocked

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "firmware" / "python"
PHRASE = "synthetic-test-phrase"
PASSWORD = "testing password only"


class OfflineTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.path = self.root / "vault.dat"
        self.vault = Vault(self.path)

    def test_lock_tampering_and_wrong_password(self):
        with self.assertRaises(VaultError):
            self.vault.create("short")
        self.vault.create(PASSWORD)
        self.vault.add_key("first", PHRASE)
        blob = self.path.read_bytes()
        self.assertNotIn(PHRASE.encode(), blob)
        if os.name == "posix":
            self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)
        with self.assertRaises(VaultError):
            self.vault.create(PASSWORD)
        self.vault.lock()
        with self.assertRaises(VaultLocked):
            self.vault.keys()
        self.vault.open(PASSWORD)
        self.assertEqual(self.vault.keys()[0]["phrase"], PHRASE)
        with self.assertRaises(VaultError):
            self.vault.open("wrong")
        self.assertFalse(self.vault.is_open)
        self.path.write_bytes(blob[:-1] + bytes([blob[-1] ^ 1]))
        with self.assertRaises(VaultError):
            self.vault.open(PASSWORD)
        self.assertFalse(self.vault.is_open)

    def test_legacy_migration_and_failed_save(self):
        salt, nonce = os.urandom(16), os.urandom(12)
        key = hashlib.pbkdf2_hmac("sha256", b"old", salt, 300000)
        records = [{"phrase": PHRASE, "label": "old", "created": 1}]
        plain = json.dumps({"magic": "MILVAULT1", "keys": records}).encode()
        blob = b"MILV" + salt + nonce + AESGCM(key).encrypt(nonce, plain, None)
        self.path.write_bytes(blob)
        self.vault.open("old")
        self.assertTrue(self.vault.legacy)
        with self.assertRaises(VaultError):
            self.vault.add_key("new", PHRASE)
        with patch("os.replace", side_effect=OSError), self.assertRaises(OSError):
            self.vault.delete_key(0)
        self.assertEqual(self.path.read_bytes(), blob)
        self.assertEqual(self.vault.keys(), records)
        self.assertEqual(list(self.root.iterdir()), [self.path])
        self.vault.change_passphrase(PASSWORD)
        self.assertFalse(self.vault.legacy)
        self.vault.open(PASSWORD)
        self.assertEqual(self.vault.keys(), records)
        self.assertTrue(self.vault.legacy_binding("old"))
        self.assertEqual(self.vault.binding_uid("old").hex(), config_gen.binding_id(PHRASE))
        with self.assertRaises(VaultError):
            self.vault.open("old")

    def test_v2_upgrade_and_pair_secrets(self):
        salt, nonce = os.urandom(16), os.urandom(12)
        from vault import _derive_key
        header = b"ZNV2" + salt
        old = [{"phrase": PHRASE, "label": "old", "created": 1}]
        plain = json.dumps({"magic": "MILVAULT1", "keys": old}).encode()
        key = _derive_key(PASSWORD, salt, b"ZNV2")
        self.path.write_bytes(header + nonce + AESGCM(key).encrypt(nonce, plain, header))
        self.vault.open(PASSWORD)
        original = self.vault.binding_uid("old")
        self.vault.add_key("new", PHRASE)
        secret = self.vault._keys[1]["pair_secret"]
        self.assertEqual(len(bytes.fromhex(secret)), 32)
        self.assertNotIn("pair_secret", self.vault.keys()[1])
        self.assertNotIn(secret.encode(), self.path.read_bytes())
        self.assertEqual(self.path.read_bytes()[:4], b"ZNV3")
        uid = self.vault.binding_uid("new")
        self.assertTrue(any(uid[2:]))
        self.assertNotEqual(uid, original)
        self.assertFalse(self.vault.legacy_binding("new"))
        self.vault.change_passphrase("a different vault password")
        self.vault.lock()
        with self.assertRaises(VaultLocked):
            self.vault.binding_uid("new")
        self.vault.open("a different vault password")
        self.assertEqual(self.vault.binding_uid("new"), uid)
        self.assertEqual(self.vault.binding_uid("old"), original)
        container_key = self.vault.firmware_key("new", "sb_nano")
        self.vault.delete_key(1)
        self.vault.add_key("new", PHRASE)
        self.assertNotEqual(self.vault.binding_uid("new"), uid)
        self.assertNotEqual(self.vault.firmware_key("new", "sb_nano"), container_key)

    def _run_flags(self, binding_id="", generic=False, target="test", flags=()):
        env = {"PIOENV": target, "BUILD_FLAGS": list(flags), "ENV": {"ZARNITSA_BINDING_ID": binding_id}}
        class BuildEnv(dict):
            def Append(self, **values):
                self.update(values)

            def GetOption(self, option):
                return False

        env = BuildEnv(env)
        output = io.StringIO()
        with (contextlib.chdir(self.root / "firmware"), contextlib.redirect_stdout(output),
              patch.dict(os.environ, ZARNITSA_BINDING_ID=binding_id,
                         ZARNITSA_GENERIC_BUILD="1" if generic else "0"),
              patch.object(sys, "path", [str(TOOLS), *sys.path])):
            runpy.run_path(str(TOOLS / "build_flags.py"),
                           init_globals={"Import": lambda _: None, "env": env})
        return env, output.getvalue()

    def test_wired_rx_rejects_credentials_and_requires_network_free_build(self):
        work = self.root / "firmware"
        work.mkdir()
        target = "Unified_ESP8285_2400_RX_via_UART_Wired"
        flags = ["-DZARNITSA_WIRED_RX"]
        defines = work / "user_defines.txt"
        defines.write_text("-DAUTO_WIFI_ON_INTERVAL=60\n")
        with self.assertRaises(ValueError):
            self._run_flags(target=target)
        for generic in (False, True):
            env, _ = self._run_flags(target=target, flags=flags, generic=generic)
            self.assertIs(env["OPTIONS_JSON"]["wired-rx"], True)
            self.assertEqual(env["OPTIONS_JSON"]["wifi-on-interval"], -1)
            self.assertFalse(any("AUTO_WIFI_ON_INTERVAL" in f for f in env["BUILD_FLAGS"]))
        for define in ('-DHOME_WIFI_SSID="dummy"', '-DHOME_WIFI_PASSWORD="dummy"',
                       '-DMY_BINDING_PHRASE="manual"', '-DMY_UID=1,2,3,4,5,6'):
            defines.write_text(define)
            with self.assertRaises(ValueError):
                self._run_flags(target=target, flags=flags)

    def test_build_does_not_persist_phrase_or_print_options(self):
        work = self.root / "firmware"
        work.mkdir()
        (work / "user_defines.txt").write_text('-DHOME_WIFI_PASSWORD="dummy-wifi"\n')
        path = config_gen.write(self.root, {"binding_phrase": PHRASE})
        binding_id = config_gen.binding_id(PHRASE)
        for value in (PHRASE, binding_id):
            self.assertNotIn(value, Path(path).read_text(encoding="utf-8"))
        for define in ('-DHOME_WIFI_PASSWORD="dummy-wifi"', '-DMY_BINDING_PHRASE="manual"',
                       '-DMY_UID=1,2,3,4,5,6'):
            (work / "user_defines.txt").write_text(define)
            with self.assertRaises(ValueError):
                self._run_flags(generic=True)
        (work / "user_defines.txt").write_text("#-DMY_BINDING_PHRASE=\"example\"")
        with patch("os.urandom", return_value=b"123456"):
            env, output = self._run_flags(binding_id, generic=True)
            standalone, _ = self._run_flags()
            Path(path).write_text(f'-DMY_BINDING_PHRASE="{PHRASE}"\n')
            legacy, old_output = self._run_flags()
        self.assertNotIn("uid", standalone["OPTIONS_JSON"])
        self.assertNotIn("uid", env["OPTIONS_JSON"])
        mask = env["OPTIONS_JSON"]["zarnitsa-mask"]
        uid = bytes.fromhex(binding_id)
        self.assertEqual([x ^ m for x, m in zip(uid, mask)], legacy["OPTIONS_JSON"]["uid"])
        self.assertNotIn("ZARNITSA_BINDING_ID", env["ENV"])
        for value in (PHRASE, binding_id, "dummy-wifi", "UID bytes:", "build flags:"):
            self.assertNotIn(value, output + old_output)
        self.assertFalse(any("MY_UID" in flag for flag in env["BUILD_FLAGS"]))

    def test_runner_filters_private_diagnostics(self):
        log = []
        runner = backend.Runner(str(self.root), log.append, Mock())
        process = Mock(returncode=0, stdout=[
            "normal\n", "UID bytes: sample\n", "build flags: sample\n",
            '-DHOME_WIFI_PASSWORD=sample\n', '{"uid": "sample"}\n'])
        with (patch.object(subprocess, "Popen", return_value=process) as popen,
              patch.dict(os.environ, ZARNITSA_BINDING_ID="dummy")):
            runner._worker(["build"], "test", None)
            self.assertNotIn("ZARNITSA_BINDING_ID", popen.call_args.kwargs["env"])
            runner._worker(["seal"], "test", b"dummy")
            process.communicate.assert_called_once_with(b"dummy")
            self.assertEqual(popen.call_args.kwargs["stdout"], subprocess.DEVNULL)
            self.assertEqual(popen.call_args.kwargs["stderr"], subprocess.DEVNULL)
        self.assertEqual(log, ["normal"])
        self.assertNotIn("dummy", popen.call_args.args[0])

    def test_flasher_sends_options_outside_command_line(self):
        flasher = runpy.run_path(str(ROOT / "flasher" / "milflasher.py"))
        build = flasher["build"]
        (self.root / "firmware.bin").touch()
        options = '{"test":"private-sample"}'
        with (patch.dict(build.__globals__, find_pio=lambda: "pio",
                         build_dir=lambda _: str(self.root), OUT_DIR=str(self.root),
                         read_options_json=lambda _: options),
              patch("subprocess.run", return_value=Mock(returncode=0)) as run,
              patch.dict(os.environ, ZARNITSA_BINDING_ID="dummy"),
              contextlib.redirect_stdout(io.StringIO()) as log):
            build("tx12", generic=True)
            self.assertFalse((self.root / "tx12.bin").exists())
            self.assertEqual(run.call_args_list[0].kwargs["env"]["ZARNITSA_GENERIC_BUILD"], "1")
            self.assertNotIn("ZARNITSA_BINDING_ID", run.call_args_list[0].kwargs["env"])
            build("tx12")
            self.assertTrue((self.root / "tx12.bin").exists())
        self.assertNotIn(options, log.getvalue())
        self.assertNotIn(options, run.call_args.args[0])
        self.assertEqual(run.call_args.kwargs["input"], options.encode())

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_generate_button_saves_and_selects_one_key_for_both_boards(self):
        import milstudio
        (self.root / "firmware").mkdir()
        with (patch.object(milstudio, "app_dir", return_value=str(self.root)),
              patch.object(backend, "find_repo_root", return_value=str(self.root))):
            app = milstudio.MilStudio()
            self.addCleanup(app.destroy)
            app.vault.create(PASSWORD)
            app.vault.add_key("previous", PHRASE)
            app.on_vault_opened()
            page, link = app.pages["vault"], app.pages["link"]
            page.refresh()
            link.save()
            self.assertEqual(app.cfg["binding_label"], "previous")
            with patch("os.replace", side_effect=OSError):
                page._generate_button.invoke()
            self.assertEqual(link.key_var.get(), "previous")
            self.assertEqual(len(app.vault.keys()), 1)
            self.assertIn("vault.dat", page._key_status.cget("text"))

            page._generate_button.invoke()
            label = link.key_var.get()
            self.assertTrue(label.startswith("Пара "))
            self.assertIn(label, page._key_status.cget("text"))
            self.assertEqual(app.cfg["binding_label"], "previous")
            saved = Vault(self.path)
            saved.open(PASSWORD)
            self.assertEqual(len(saved.keys()), 2)
            self.assertFalse(saved.legacy_binding(label))
            uid = saved.binding_uid(label)
            self.assertNotEqual(uid, saved.binding_uid("previous"))
            self.assertNotIn(saved.keys()[1]["phrase"], page._key_status.cget("text"))
            page._label.insert(0, "previous")
            page._generate_button.invoke()
            self.assertIn("занято", page._key_status.cget("text"))
            self.assertEqual(link.key_var.get(), label)

            link.save()
            app.runner = Mock(busy=False)
            devices = Mock()
            devices.selected_port.return_value = "COM8"
            devices.erase.return_value = False
            app.flash_pair(devices)
            page._generate_button.invoke()
            self.assertIn("Дождитесь", page._key_status.cget("text"))
            for _ in range(6):
                app._step_done(True, "ok")
            self.assertEqual([c.args for c in app.runner.seal.call_args_list], [
                (p, saved.firmware_key(label, p), uid) for p in ("tx12", "sb_nano")])

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_desktop_lock_clears_pending_work_and_private_text(self):
        import milstudio
        (self.root / "firmware").mkdir()
        with (patch.object(milstudio, "app_dir", return_value=str(self.root)),
              patch.object(backend, "find_repo_root", return_value=str(self.root))):
            app = milstudio.MilStudio()
            self.addCleanup(app.destroy)
            app._show("vault")
            page = app.pages["vault"]
            page._pass.insert(0, PASSWORD)
            with patch("pages.simpledialog.askstring", return_value=PASSWORD):
                page._unlock()
            self.assertTrue(app.vault.is_open)
            page._label.insert(0, "example")
            page._phrase.insert(0, PHRASE)
            page._generate_button.invoke()
            self.assertEqual(app.vault.keys()[0]["phrase"], PHRASE)
            with patch("pages.messagebox.askyesno", return_value=False):
                page._delete(0)
            self.assertEqual(len(app.vault.keys()), 1)
            link = app.pages["link"]
            link.save()
            self.assertNotIn("binding_phrase", app.cfg)
            self.assertNotIn(PHRASE, (self.root / "settings.json").read_text(encoding="utf-8"))
            self.assertTrue(app._ensure_config())
            app.runner = Mock(busy=False)
            devices = Mock()
            devices.selected_port.return_value = "COM8"
            devices.erase.return_value = False
            app.flash_pair(devices)
            app.runner.build.assert_called_once_with("tx12")
            app._step_done(True, "built")
            app.runner.seal.assert_called_once_with("tx12", app.vault.firmware_key("example", "tx12"),
                                                    app.vault.binding_uid("example"))
            app._step_done(True, "sealed")
            app.runner.flash_uart.assert_called_once_with(
                "tx12", app.vault.firmware_key("example", "tx12"), "COM8", False)
            app._step_done(True, "flashed")
            app.runner.build.assert_called_with("sb_nano")
            app.vault.add_key("second", "a second phrase")
            app._step_done(True, "built")
            self.assertFalse(app._queue)
            self.assertEqual(app.runner.seal.call_count, 1)
            link.key_var.set("second")
            app.flash("tx12", devices)
            self.assertEqual(app.runner.flash_uart.call_count, 1)
            link.key_var.set("example")
            app.build_and_flash("sb_nano", devices)
            self.assertTrue(app._queue)
            app._last_activity -= milstudio.IDLE_SECONDS + 1
            app._check_idle()
            app._step_done(True, "built")
            app.flash("tx12", devices)
            self.assertEqual(app.runner.flash_uart.call_count, 1)
            self.assertFalse(app.vault.is_open)
            self.assertFalse(app._queue)
            self.assertEqual(link.key_preview.cget("text"), "")
            self.assertFalse(app._ensure_config())


if __name__ == "__main__":
    unittest.main()
