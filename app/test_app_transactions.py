"""Headless checks for the desktop controller. No devices or subprocesses."""

from itertools import product
import json
import os
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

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
    def test_only_a_successful_build_publishes_tx_and_rx_separately(self):
        app = desktop()
        app._publish_preset = "sb_nano"
        with patch.object(app, "_publish_firmware") as publish:
            app._step_done(False, "Шифрование sb_nano.znfw — ошибка")
        publish.assert_not_called()
        self.assertIsNone(app._publish_preset)

        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        app.repo_root = str(root)
        app.cfg = {"binding_label": "pair"}
        app.vault.firmware_key.return_value = b"k" * 32
        calls = []

        def export(path, board, key, folder, name):
            calls.append((Path(folder), name, board["pio_env"]))
            Path(folder).mkdir(parents=True, exist_ok=True)
            (Path(folder) / (name + ".bin")).write_bytes(b"\xe9bin")
            (Path(folder) / (name + ".bin.gz")).write_bytes(b"\x1f\x8bgz")

        boards = {"tx12": {"pio_env": "TX_ENV"}, "sb_nano": {"pio_env": "RX_ENV"}}
        with patch.object(app, "_flash_tools", return_value=(Mock(PRESETS=boards), Mock(export_flashable=export))):
            app._publish_firmware("tx12")
            app._publish_firmware("sb_nano")
        self.assertEqual(calls, [
            (root / "proshivka" / "tx", "tx12", "TX_ENV"),
            (root / "proshivka" / "rx", "sb_nano", "RX_ENV"),
        ])
        logged = "\n".join(call.args[0] for call in app.pages["console"].append.call_args_list)
        self.assertIn("proshivka/tx/tx12.bin", logged)
        self.assertIn("tx12.bin.gz", logged)
        self.assertIn("proshivka/rx/sb_nano.bin.gz", logged)
        self.assertIn("не распаковывайте", logged)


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
