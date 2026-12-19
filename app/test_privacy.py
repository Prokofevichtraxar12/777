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
from diagnostics import build_expectation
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

    def test_invalid_records_never_unlock_or_replace_the_vault(self):
        valid = dict(label="first", phrase=PHRASE, created=1)
        salt = os.urandom(16)
        key = hashlib.pbkdf2_hmac("sha256", b"old", salt, 300000)
        for bad in (None, {"phrase": PHRASE}, dict(valid, phrase=42),
                    dict(valid, created=10**30), dict(valid, phrase="another")):
            with self.subTest(bad=bad):
                nonce = os.urandom(12)
                plain = json.dumps({"magic": "MILVAULT1", "keys": [valid, bad]}).encode()
                blob = b"MILV" + salt + nonce + AESGCM(key).encrypt(nonce, plain, None)
                self.path.write_bytes(blob)
                with self.assertRaises(VaultError):
                    self.vault.open("old")
                self.assertFalse(self.vault.is_open)
                self.assertEqual(self.path.read_bytes(), blob)

    def test_legacy_migration_and_failed_save(self):
        salt, nonce = os.urandom(16), os.urandom(12)
        key = hashlib.pbkdf2_hmac("sha256", b"old", salt, 300000)
        records = [{"phrase": PHRASE, "label": "old", "created": 1}]
        plain = json.dumps({"magic": "MILVAULT1", "keys": records}).encode()
        blob = b"MILV" + salt + nonce + AESGCM(key).encrypt(nonce, plain, None)
        self.path.write_bytes(blob)
        self.vault.open("old")
        self.assertTrue(self.vault.legacy)
        with patch("os.replace", side_effect=OSError), self.assertRaises(OSError):
            self.vault.delete_key(0)
        self.assertEqual(self.path.read_bytes(), blob)
        self.assertEqual(self.vault.keys(), records)
        self.assertEqual(list(self.root.iterdir()), [self.path])
        self.vault.change_passphrase(PASSWORD)
        self.assertFalse(self.vault.legacy)
        self.vault.open(PASSWORD)
        self.assertEqual(self.vault.keys(), records)
        with self.assertRaises(VaultError):
            self.vault.open("old")

    def _run_flags(self, binding_id="", generic=False):
        env = {"PIOENV": "test", "ENV": {"ZARNITSA_BINDING_ID": binding_id}}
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

    def test_optional_config_validation_and_explicit_overrides(self):
        cfg = dict(binding_phrase=PHRASE, callsign="Test_1-A", disconnect_sec=30,
                   relay_enabled=True, relay_led_channel=8, relay_led_pos=33,
                   txpower_enabled=True, txpower_channel=16, txpower_p1=25, txpower_p2=-100)
        self.assertEqual(config_gen.validate(cfg), [])
        for position in (11, 21, 22, 31, 32, 33, 99):
            self.assertEqual(config_gen.validate(dict(cfg, relay_led_pos=position, relay_led_mode=1,
                                                      txpower_p1=32767, txpower_p2=-32767)), [])
        on = config_gen.render(cfg).splitlines()
        off = config_gen.render({"binding_phrase": PHRASE}).splitlines()
        for value in ('DEVICE_NAME="Test_1-A"', 'DISCONNECT_TIMEOUT_SEC=30', 'RELAY="0,0,0,8,33,0"',
                      'TX_POWER="16,25,-100,0,0,0,0"'):
            name = value.split("=")[0]
            self.assertIn("-D" + value, on)
            self.assertNotIn("!-D" + name, on)
            self.assertIn("!-D" + name, off)
        for key, values in (
                ("callsign", ("x y", "x\\", "x$abc", "x;abc", "x" * 17)),
                ("disconnect_sec", (-1, 601)), ("relay_led_channel", (0, 5, 13, 17)),
                ("relay_led_pos", (10, 12, 20, 23, 30, 34, 101)), ("relay_led_mode", (-1, 2)),
                ("txpower_channel", (0, 5, 17)), ("txpower_p1", (0, -32768, 32768)),
                ("txpower_p2", (0,)), ("txpower_p4", (250,))):
            for value in values:
                with self.subTest(key=key, value=value):
                    self.assertTrue(config_gen.validate(dict(cfg, **{key: value})))

    def test_switches_cannot_silently_share_an_aux(self):
        cfg = dict(binding_phrase=PHRASE, autotune_channel=7, relay_enabled=True,
                   relay_led_channel=7, txpower_enabled=True, txpower_channel=7,
                   txpower_p1=10, txpower_p2=25)
        for changes in ({}, {"relay_enabled": False}, {"txpower_enabled": False},
                        {"autotune_enabled": False}):
            self.assertTrue(any("CH7: конфликт" in e for e in config_gen.validate(dict(cfg, **changes))))
        self.assertEqual(config_gen.validate(dict(cfg, relay_led_channel=8, txpower_channel=9,
                                                  fast_mask=2)), [])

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

    def test_frozen_app_looks_beside_the_executable(self):
        for marker in backend.REPO_MARKERS:
            path = self.root / marker
            path.parent.mkdir(exist_ok=True)
            path.touch()
        with (patch.object(sys, "frozen", True, create=True),
              patch.object(sys, "executable", str(self.root / "Зарница.exe"))):
            self.assertEqual(backend.find_repo_root(), str(self.root))

    def test_flasher_sends_options_outside_command_line(self):
        flasher = runpy.run_path(str(ROOT / "flasher" / "milflasher.py"))
        build = flasher["build"]
        (self.root / "firmware.bin").touch()
        options = '{"test":"private-sample"}'
        with (patch.dict(build.__globals__, find_pio=lambda: "pio",
                         build_dir=lambda _: str(self.root), OUT_DIR=str(self.root),
                         read_configuration=lambda _: (128, b"Unified", options.encode())),
              patch("subprocess.run", return_value=Mock(returncode=0)) as run,
              patch.dict(os.environ, ZARNITSA_BINDING_ID="dummy"),
              contextlib.redirect_stdout(io.StringIO()) as log):
            build("tx12", generic=True)
            self.assertFalse((self.root / "tx12.bin").exists())
            self.assertEqual(run.call_args_list[0].kwargs["stdin"], subprocess.DEVNULL)
            self.assertEqual(run.call_args_list[0].kwargs["env"]["ZARNITSA_GENERIC_BUILD"], "1")
            self.assertNotIn("ZARNITSA_BINDING_ID", run.call_args_list[0].kwargs["env"])
            build("tx12")
            self.assertTrue((self.root / "tx12.bin").exists())
        self.assertNotIn(options, log.getvalue())
        self.assertNotIn(options, run.call_args.args[0])
        self.assertEqual(run.call_args.kwargs["input"], options.encode())

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_bad_settings_never_launch_an_implicit_default_build(self):
        import milstudio
        path = self.root / "settings.json"
        path.write_text('{"fast_mask":"invalid"}', encoding="utf-8")
        with patch.object(milstudio, "app_dir", return_value=str(self.root)):
            app = milstudio.MilStudio()
            self.addCleanup(app.destroy)
            self.assertIn("settings.json", app.status.cget("text"))
            for text in ("{", "[]", '{"txpower_enabled":"false"}', '{"binding_label":null}',
                         '{"fast_mask":128}', '{"band1_min": [0]}'):
                path.write_text(text, encoding="utf-8")
                self.assertEqual(app._load_settings(), {})
                self.assertTrue(app.settings_error)
                self.assertFalse(app._ensure_config())
                app.pages["link"].save()
                self.assertIn("settings.json", app.pages["link"].error_label.cget("text"))
                self.assertEqual(path.read_text(encoding="utf-8"), text)
            path.write_text('{"fast_mask":2}', encoding="utf-8")
            with patch("os.replace", side_effect=OSError), self.assertRaises(OSError):
                config_gen.atomic_write(path, "{}")
            self.assertEqual(app._load_settings(), {"fast_mask": 2})
            self.assertFalse(app.settings_error)

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_legacy_failsafe_requires_confirmation_before_build_or_flash(self):
        import milstudio
        (self.root / "firmware").mkdir()
        settings = self.root / "settings.json"
        old = dict(failsafe_enabled=True, failsafe_channel=7, failsafe_delay_ms=1000,
                   fs_ch1=1, fs_val1=1000)
        settings.write_text(json.dumps(dict(old, binding_label="test")), encoding="utf-8")
        with (patch.object(milstudio, "app_dir", return_value=str(self.root)),
              patch.object(backend, "find_repo_root", return_value=str(self.root))):
            app = milstudio.MilStudio()
            self.addCleanup(app.destroy)
            self.assertIn("FAILSAFE", app.status.cget("text"))
            app.vault.create(PASSWORD)
            app.vault.add_key("test", PHRASE)
            app.on_vault_opened()
            app.pages["devices"]._apply_profile("Весь диапазон")
            link = app.pages["link"]
            self.assertFalse(old.keys() & link.collect().keys())
            self.assertFalse(app._ensure_config())
            self.assertFalse(app._ensure_config(build=False))
            flags = self.root / "firmware" / "super_defines.txt"
            with patch("milstudio.messagebox.askyesno", return_value=False) as confirm:
                link.save()
                confirm.assert_called_once()
            self.assertFalse(flags.exists())
            self.assertTrue(json.loads(settings.read_text(encoding="utf-8"))["failsafe_enabled"])
            with patch("milstudio.messagebox.askyesno", return_value=True):
                link.save()
            self.assertFalse(old.keys() & json.loads(settings.read_text(encoding="utf-8")).keys())
            self.assertTrue(app._ensure_config())
            self.assertEqual([s for s in flags.read_text(encoding="utf-8").splitlines()
                              if "FAILSAFE" in s], ["!-DFAILSAFE"])

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_generate_key_saves_and_selects_both_boards(self):
        import milstudio
        (self.root / "firmware").mkdir()
        with (patch.object(milstudio, "app_dir", return_value=str(self.root)),
              patch.object(backend, "find_repo_root", return_value=str(self.root))):
            app = milstudio.MilStudio()
            self.addCleanup(app.destroy)
            app.vault.create(PASSWORD)
            app.vault.add_key("previous", PHRASE)
            app.on_vault_opened()
            page, link, catalog = (app.pages[k] for k in ("vault", "link", "devices"))
            page.refresh()
            link.save()
            with patch("os.replace", side_effect=OSError):
                page._generate_button.invoke()
            self.assertEqual(link.key_var.get(), "previous")
            self.assertEqual(len(app.vault.keys()), 1)
            self.assertIn("vault.dat", page._key_status.cget("text"))

            page._generate_button.invoke()
            label = link.key_var.get()
            self.assertTrue(label.startswith("Пара "))
            self.assertEqual(catalog.key.get(), label)
            self.assertEqual(app.cfg["binding_label"], "previous")
            self.assertFalse(app._ensure_config())
            self.vault.open(PASSWORD)
            phrase = self.vault.keys()[1]["phrase"]
            self.assertTrue(phrase)
            self.assertNotIn(phrase, page._key_status.cget("text"))
            page._label.insert(0, "previous")
            page._generate_button.invoke()
            self.assertIn("занято", page._key_status.cget("text"))

            original = (self.root / "settings.json").read_bytes()
            link.callsign_var.set("Draft")
            catalog._apply_profile("Весь диапазон")
            self.assertEqual(app.pages["link"].key_var.get(), label)
            self.assertEqual(app.pages["link"].callsign_var.get(), "Draft")
            self.assertEqual((self.root / "settings.json").read_bytes(), original)
            self.assertFalse(app._ensure_config(build=False))
            app.pages["link"].save()
            for path in ("settings.json", "firmware/super_defines.txt"):
                self.assertNotIn(phrase, (self.root / path).read_text(encoding="utf-8"))
            app.runner = Mock(busy=False)
            catalog.flash.port_vars["tx12"].set("COM7")
            catalog.flash.method_vars["sb_nano"].set("WiFi")
            app.flash_pair(catalog.flash)
            page._generate_button.invoke()
            self.assertIn("Дождитесь", page._key_status.cget("text"))
            for _ in range(7):
                app._step_done(True, "ok")
            self.assertEqual([call.args for call in app.runner.seal.call_args_list], [
                (p, self.vault.firmware_key(label, p), bytes.fromhex(config_gen.binding_id(phrase)),
                 build_expectation(app.cfg))
                for p in ("tx12", "sb_nano")])
            app.runner.flash_wifi.assert_called_once_with(
                "sb_nano", self.vault.firmware_key(label, "sb_nano"), "10.0.0.1", build_expectation(app.cfg))
            with patch("pages.messagebox.askyesno", return_value=False):
                page._delete(1)
            self.assertEqual(len(app.vault.keys()), 2)
            with patch("pages.messagebox.askyesno", return_value=True):
                page._delete(1)
            self.assertEqual(app.vault_key_labels(), ["previous"])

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
            catalog = app.pages["devices"]
            self.assertEqual(catalog.key.cget("values"), ["example"])
            catalog._pick_key("example")
            link = app.pages["link"]
            link.bind_rate.set("44")
            link.fast_vars[1].set(True)
            self.assertFalse(app._ensure_config())
            link.save()
            flags = (self.root / "firmware" / "super_defines.txt").read_text(encoding="utf-8").splitlines()
            for flag in ("-DBINDING_RATE=44", "-DZARNITSA_SESSION_LINK", "-DZARNITSA_AIR_CRYPTO"):
                self.assertIn(flag, flags)
            app._show("devices")
            self.assertEqual(catalog.key.get(), "example")
            self.assertNotIn("binding_phrase", app.cfg)
            self.assertNotIn(PHRASE, (self.root / "settings.json").read_text(encoding="utf-8"))
            self.assertTrue(app._ensure_config())
            link.relay_var.set(True)
            self.assertFalse(app._ensure_config())
            link.relay_var.set(False)
            link.callsign_var.set("Test")
            self.assertFalse(app._ensure_config())
            link.callsign_var.set("")
            link.bind_rate.set("50")
            self.assertFalse(app._ensure_config())
            link.bind_rate.set("44")
            link.fast_vars[0].set(True)
            self.assertFalse(app._ensure_config())
            link.fast_vars[0].set(False)
            link.dual_var.set(True)
            self.assertFalse(app._ensure_config())
            link.dual_var.set(False)
            app.runner = Mock(busy=False)
            catalog.change_role("rx")
            catalog.choose(next(d for d in catalog.devices if d.preset == "bf_nano"))
            devices = catalog.flash
            for preset in catalog.selected_pair():
                devices.port_vars[preset].set("COM8")
            app.flash_pair(devices)  # same serial port
            devices.method_vars["tx12"].set("WiFi")
            devices.method_vars["bf_nano"].set("WiFi")
            app.flash_pair(devices)  # same AP address
            devices.addr_vars["bf_nano"].set("not an IPv4 address")
            app.flash_pair(devices)
            app.runner.build.assert_not_called()
            devices.method_vars["tx12"].set("UART")
            devices.method_vars["bf_nano"].set("UART")
            devices.port_vars["bf_nano"].set("COM9")
            app.flash_pair(devices)
            app.runner.build.assert_called_once_with("tx12")
            app._step_done(True, "built")
            app.runner.seal.assert_called_once_with("tx12", app.vault.firmware_key("example", "tx12"),
                                                    bytes.fromhex(config_gen.binding_id(PHRASE)),
                                                    build_expectation(app.cfg))
            app._step_done(True, "sealed")
            app.runner.build.assert_called_with("bf_nano")
            app._step_done(True, "built")
            app._step_done(True, "sealed")
            app.runner.verify_pair.assert_called_once_with(
                "tx12", "bf_nano", app.vault.firmware_key("example", "tx12") +
                app.vault.firmware_key("example", "bf_nano"), build_expectation(app.cfg))
            app.runner.flash_uart.assert_not_called()
            app._step_done(False, "incompatible")
            self.assertFalse(app._queue)
            app.runner.flash_uart.assert_not_called()
            app.flash_pair(devices)
            for _ in range(5):
                app._step_done(True, "ok")
            app.runner.flash_uart.assert_called_once_with(
                "tx12", app.vault.firmware_key("example", "tx12"), "COM8", False, build_expectation(app.cfg))
            app.vault.add_key("second", "a second phrase")
            app._step_done(True, "flashed")
            self.assertFalse(app._queue)
            self.assertEqual(app.runner.seal.call_count, 4)
            link.key_var.set("second")
            app.flash("tx12", devices)
            self.assertEqual(app.runner.flash_uart.call_count, 1)
            link.key_var.set("example")
            app.build_and_flash("bf_nano", devices)
            self.assertTrue(app._queue)
            app._last_activity -= milstudio.IDLE_SECONDS + 1
            app._check_idle()
            app._step_done(True, "built")
            app.flash("tx12", devices)
            self.assertEqual(app.runner.flash_uart.call_count, 1)
            self.assertFalse(app.vault.is_open)
            self.assertFalse(app._queue)
            self.assertEqual(link.key_preview.cget("text"), "")
            self.assertNotIn("example", catalog.key.cget("values"))
            self.assertNotEqual(catalog.key.get(), "example")
            self.assertFalse(app._ensure_config())

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_pair_selector_targets_only_selected_tx_and_rx(self):
        import milstudio
        with (patch.object(milstudio, "app_dir", return_value=str(self.root)),
              patch.object(backend, "find_repo_root", return_value=str(self.root))):
            app = milstudio.MilStudio()
            self.addCleanup(app.destroy)
            page = app.pages["devices"]
            app._start = Mock()
            self.assertEqual(app.pages["link"].b1min.get(), 2100)
            self.assertEqual(app.pages["link"].b1max.get(), 2700)
            self.assertEqual(page.selected_pair(), ("tx12", "sb_nano"))
            presets = {d.preset: d for d in page.devices if d.preset}
            for tx in ("micro1w", "tx12"):
                for rx in ("bf_nano", "sb_nano"):
                    page.change_role("tx")
                    page.choose(presets[tx])
                    page.change_role("rx")
                    page.choose(presets[rx])
                    page.review()
                    visible = {key for key, frame in page.flash.cards.items() if frame.winfo_manager()}
                    self.assertEqual(visible, {tx, rx})
                    page.flash.flash_pair()
                    app._start.assert_called_with((tx, rx), page.flash)
                    app.check_pair()
                    app._start.assert_called_with((tx, rx), build=False)
                    page.show_catalog()


if __name__ == "__main__":
    unittest.main()
