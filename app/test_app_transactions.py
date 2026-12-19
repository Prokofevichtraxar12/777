"""Headless checks for the desktop controller. No devices or subprocesses."""

from itertools import product
import json
import os
import sys
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

import backend
import config_gen
import milstudio
import theme


def desktop():
    app = object.__new__(milstudio.MilStudio)
    app._queue = []
    app._queue_cancelled = False
    app._running = False
    app.runner = Mock(busy=False)
    app.status = Mock()
    app.pages = {name: Mock() for name in ("console", "link", "vault", "devices")}
    app.cfg = {"binding_label": "pair"}
    app.pages["link"].key_var.get.return_value = "pair"
    app.vault = Mock(is_open=True)
    app.vault_button = Mock()
    return app


class QueueTests(unittest.TestCase):
    def setUp(self):
        self.app = desktop()
        self.enterContext(patch.object(theme, "icon"))

    def start(self, *steps):
        app = self.app
        app._queue.extend((app.vault.revision, "pair", step) for step in steps)
        app._pump()

    def test_lock_drops_rx_but_waits_for_tx_and_reports_incomplete_pair(self):
        app = self.app
        tx, rx = Mock(return_value=True), Mock(return_value=True)
        self.start(tx, rx)
        tx.assert_called_once()
        app.lock_vault()
        self.assertFalse(app._queue)
        self.assertTrue(app.operation_pending)
        self.assertEqual(app.status.configure.call_args.kwargs["text_color"], theme.WARNING)
        app.runner.cancel.assert_not_called()

        # Opening the vault again before TX finishes must not resume the pair.
        app.vault.revision = object()
        app._step_done(True, "TX — готово")
        rx.assert_not_called()
        self.assertFalse(app.operation_pending)
        app.status.configure.assert_called_with(text="● Операция отменена", text_color=theme.DANGER)

        self.start(rx)
        app._step_done(True, "RX — готово")
        rx.assert_called_once()
        app.status.configure.assert_called_with(text="● Операция завершена", text_color=theme.SUCCESS)

    def test_idle_lock_cancels_the_queue_but_does_not_hide_step_failures(self):
        app = self.app
        app.after = Mock()
        for ok in (True, False):
            with self.subTest(ok=ok):
                pending = Mock()
                self.start(Mock(return_value=True), pending)
                app._last_activity = time.monotonic() - milstudio.IDLE_SECONDS
                app._check_idle()
                self.assertFalse(app._queue)
                app._step_done(ok, "TX")
                pending.assert_not_called()
                self.assertFalse(app.operation_pending)
                app.status.configure.assert_called_with(
                    text="● Операция отменена" if ok else "● Ошибка · откройте консоль", text_color=theme.DANGER)

    def test_lock_during_final_step_does_not_cancel_completed_work(self):
        self.start(Mock(return_value=True))
        self.app.lock_vault()
        self.app._step_done(True, "RX — готово")
        self.app.status.configure.assert_called_with(text="● Операция завершена", text_color=theme.SUCCESS)


class PublishTests(unittest.TestCase):
    def arm(self, preset):
        app = desktop()
        app.cfg = {"binding_label": "pair"}
        app.vault.revision = object()
        app.vault.is_open = True
        app.vault.keys.return_value = [{"label": "pair", "phrase": "phrase-value"}]
        app.vault.firmware_key.return_value = b"k" * 32
        app.pages["link"].key_var.get.return_value = "pair"
        app.pages["devices"].selected = {"board": Mock(preset=preset)}
        app._ensure_config = Mock(return_value=True)
        app.blackbox = Mock()
        app.blackbox.replay.return_value = []
        app.runner.build.return_value = True
        app.runner.seal.return_value = True
        app.runner.flash_uart.return_value = True
        app.progress = Mock()
        app._end_progress = Mock()
        return app

    def test_failed_seal_does_not_publish(self):
        app = desktop()
        app._publish_preset = "sb_nano"
        app._publish_key = b"k" * 32
        with patch.object(app, "_publish_firmware") as publish:
            app._step_done(False, "Шифрование sb_nano.znfw — ошибка")
        publish.assert_not_called()
        self.assertIsNone(app._publish_preset)
        self.assertIsNone(app._publish_key)

    def test_only_build_button_exports_after_its_own_seal(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        calls = []

        def export(path, board, key, folder, name):
            calls.append((Path(path).name, Path(folder), name, key, board["pio_env"]))

        boards = {name: {"pio_env": name.upper()} for name in
                  ("tx12", "micro1w", "sb_nano", "bf_nano")}
        page = Mock(use_wifi=Mock(return_value=False), selected_port=Mock(return_value="COM9"),
                    erase=Mock(return_value=False))
        for preset, role in (("tx12", "tx"), ("micro1w", "tx"), ("sb_nano", "rx"), ("bf_nano", "rx")):
            paired = self.arm(preset)
            paired.repo_root = str(root)
            paired.build_and_flash(preset, page)
            paired._step_done(True, "сборка")
            self.assertIsNone(paired._publish_preset)
            paired._step_done(True, "шифрование")
            self.assertIsNone(paired._publish_preset)
            self.assertEqual(calls, [])

            app = self.arm(preset)
            app.repo_root = str(root)
            app.build(preset)
            app._step_done(True, "сборка")
            self.assertEqual(app._publish_preset, preset)
            sealed_key = app.runner.seal.call_args.args[1]
            app.cfg["binding_label"] = "other"
            with patch.object(app, "_flash_tools",
                              return_value=(Mock(PRESETS=boards), Mock(export_flashable=export))):
                app._step_done(True, "шифрование")
            self.assertIsNone(app._publish_key)
            self.assertEqual(calls, [(
                preset + ".znfw", root / "proshivka" / role, preset, sealed_key, preset.upper())])
            calls.clear()

        app = self.arm("sb_nano")
        app.repo_root = str(root)
        logged = []
        app.pages["console"].append.side_effect = logged.append
        with patch.object(app, "_flash_tools",
                          return_value=(Mock(PRESETS=boards), Mock(export_flashable=export))):
            self.assertTrue(app._publish_firmware("tx12", b"tx-key"))
            self.assertTrue(app._publish_firmware("bf_nano", b"rx-key"))
        text = "\n".join(logged)
        self.assertIn("proshivka/tx/tx12.bin", text)
        self.assertIn("tx12.bin.gz", text)
        self.assertIn("proshivka/rx/bf_nano.bin.gz", text)
        self.assertIn("не распаковывайте", text)

    def test_import_paths_are_removed_after_loading_flasher(self):
        app = desktop()
        app.repo_root = str(Path(__file__).resolve().parents[1])
        before = list(sys.path)
        flasher, private = app._flash_tools()
        self.assertEqual(sys.path, before)
        self.assertEqual(set(flasher.PRESETS), {"tx12", "micro1w", "sb_nano", "bf_nano"})
        self.assertTrue(callable(private.export_flashable))


class SaveTests(unittest.TestCase):
    phrase = "synthetic-private-phrase"
    draft = dict(binding_label="Пара", binding_phrase=phrase, callsign="New")
    old_flags = b"# existing profile, not necessarily UTF-8\r\n\xff"
    old_settings = b'{"binding_label":"pair", "callsign":"Old"}\r\n'

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.flags = self.root / "firmware" / "super_defines.txt"
        self.settings = self.root / "app" / "settings.json"
        self.flags.parent.mkdir()
        self.settings.parent.mkdir()
        self.enterContext(patch.object(milstudio, "app_dir", return_value=str(self.settings.parent)))
        self.error = Mock()

    def load(self, flags=True, settings=True):
        for present, path, data in ((flags, self.flags, self.old_flags),
                                    (settings, self.settings, self.old_settings)):
            if present:
                path.write_bytes(data)
            else:
                path.unlink(missing_ok=True)
        app = desktop()
        app.repo_root = str(self.root)
        app.cfg = app._load_settings()
        self.assertFalse(app.settings_error)
        return app

    def snapshot(self):
        return {p: p.read_bytes() if p.is_file() else None for p in self.root.rglob("*")}

    def test_either_replace_failure_preserves_exact_files_and_memory(self):
        replace = os.replace
        for flags, settings, fault in product((False, True), (False, True), (1, 2)):
            with self.subTest(flags=flags, settings=settings, fault=fault):
                app = self.load(flags, settings)
                original, before = app.cfg, self.snapshot()
                calls = []

                def fail(src, dst):
                    calls.append(Path(dst))
                    if len(calls) == fault:
                        raise OSError(self.phrase)
                    replace(src, dst)

                with patch("os.replace", side_effect=fail):
                    self.assertFalse(app.save_link_config(self.draft, self.error))
                self.assertEqual(calls[:fault], [self.flags, self.settings][:fault])
                self.assertIs(app.cfg, original)
                self.assertEqual(self.snapshot(), before)
                self.assertNotIn(self.phrase, str(self.error.configure.call_args))
                self.assertTrue(app.save_link_config(self.draft, self.error))

    def test_staging_failure_does_not_publish_even_temporarily(self):
        app = self.load()
        before = self.snapshot()
        with (patch("os.fsync", side_effect=[None, OSError]),
              patch("os.replace", wraps=os.replace) as replace):
            self.assertFalse(app.save_link_config(self.draft, self.error))
            replace.assert_not_called()
        self.assertEqual(self.snapshot(), before)

    def test_success_publishes_only_public_config_and_leaves_no_backups(self):
        app = self.load(False, False)
        self.assertTrue(app.save_link_config(self.draft, self.error))
        public = dict(binding_label="Пара", callsign="New")
        self.assertEqual(app.cfg, public)
        self.assertEqual(json.loads(self.settings.read_text(encoding="utf-8")), public)
        self.assertEqual(self.flags.read_text(encoding="utf-8"), config_gen.render(public))
        self.assertEqual(set(self.snapshot()), {self.flags, self.settings, self.flags.parent,
                                                self.settings.parent})
        for path in (self.flags, self.settings):
            self.assertNotIn(self.phrase.encode(), path.read_bytes())
            if os.name == "posix":
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)

    def test_rollback_never_replaces_or_deletes_an_intervening_edit(self):
        replace = os.replace

        def edit_then_fail(src, dst):
            if Path(dst) == self.settings:
                self.flags.write_bytes(b"other editor")
                raise OSError
            replace(src, dst)

        for flags in (False, True):
            with self.subTest(flags=flags):
                app = self.load(flags=flags)
                before = self.snapshot()
                with patch("os.replace", side_effect=edit_then_fail):
                    self.assertFalse(app.save_link_config(self.draft, self.error))
                self.assertEqual(self.snapshot(), {**before, self.flags: b"other editor"})

    def test_changed_settings_abort_the_second_replace_and_restore_flags(self):
        app = self.load()
        before = self.snapshot()
        replace = os.replace

        def edit_settings(src, dst):
            replace(src, dst)
            if Path(dst) == self.flags:
                self.settings.write_bytes(b'{"callsign":"Other"}')

        with patch("os.replace", side_effect=edit_settings):
            self.assertFalse(app.save_link_config(self.draft, self.error))
        self.assertEqual(self.snapshot(), {**before, self.settings: b'{"callsign":"Other"}'})

    def test_stale_window_cannot_overwrite_another_edit_on_save_or_build(self):
        for edited in (self.flags, self.settings):
            with self.subTest(edited=edited.name):
                app = self.load()
                app.pages["bench"] = Mock(active=False)
                app.pages["link"].collect.return_value = dict(app.cfg, binding_phrase=self.phrase)
                app.vault.keys.return_value = [dict(label="pair", phrase=self.phrase)]
                self.assertTrue(app._ensure_config())
                edited.write_bytes(b'{"callsign":"Other"}')
                before = self.snapshot()
                self.assertFalse(app.save_link_config(self.draft, self.error))
                self.assertFalse(app._ensure_config())
                self.assertEqual(self.snapshot(), before)

    def test_failed_rollback_keeps_original_and_never_reuses_its_directory(self):
        app = self.load()
        replace = os.replace

        def fail_after_first(src, dst):
            if Path(dst) == self.settings or Path(src).name == "original":
                raise PermissionError
            replace(src, dst)

        with patch("os.replace", side_effect=fail_after_first):
            self.assertFalse(app.save_link_config(self.draft, self.error))
        recovery = self.flags.parent / "super_defines.txt.saving" / "original"
        self.assertEqual(recovery.read_bytes(), self.old_flags)
        self.assertIn(recovery.parent.name, self.error.configure.call_args.kwargs["text"])
        self.assertEqual(self.settings.read_bytes(), self.old_settings)
        self.assertEqual(app.cfg["callsign"], "Old")
        before = self.snapshot()
        self.assertFalse(app.save_link_config(self.draft, self.error))
        self.assertEqual(self.snapshot(), before)


class WifiResetTests(unittest.TestCase):
    def test_reset_uses_the_card_address(self):
        app = desktop()
        app.pages["bench"] = Mock(active=False)
        app.pages["devices"].flash.address.return_value = "10.0.0.1"
        app.runner.reset_wifi.return_value = True
        app.progress = Mock()
        app.reset_wifi("sb_nano")
        app.runner.reset_wifi.assert_called_once_with("10.0.0.1", "RX")
        app.progress.set.assert_called_once_with(1, 1)

    def test_reset_rejects_a_bad_address(self):
        app = desktop()
        app.pages["bench"] = Mock(active=False)
        app.pages["devices"].flash.address.return_value = "модуль"
        app.progress = Mock()
        app.reset_wifi("tx12")
        app.runner.reset_wifi.assert_not_called()

    def _session(self, response):
        session = Mock()
        session.get.return_value = response
        session.__enter__ = Mock(return_value=session)
        session.__exit__ = Mock(return_value=False)
        fake = Mock()
        fake.Session.return_value = session
        return fake, session

    def test_model_reset_requests_the_wifi_endpoint(self):
        fake, session = self._session(Mock(status_code=200, text="Reset complete, rebooting..."))
        with patch.dict(sys.modules, {"requests": fake}):
            backend.wifi_model_reset("10.0.0.1")
        session.get.assert_called_once_with(
            "http://10.0.0.1/reset", params={"model": "1"}, timeout=10, allow_redirects=False)
        self.assertFalse(session.trust_env)

    def test_model_reset_rejects_a_failed_reply(self):
        fake, _session = self._session(Mock(status_code=500, text="no"))
        with patch.dict(sys.modules, {"requests": fake}):
            with self.assertRaises(ValueError):
                backend.wifi_model_reset("10.0.0.1")
