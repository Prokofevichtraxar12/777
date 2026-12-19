"""Headless checks for the desktop controller. No devices or subprocesses."""

import time
import unittest
from unittest.mock import Mock, patch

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
        app.status.configure.assert_called_with(text="● отменено", text_color=theme.DANGER)

        self.start(rx)
        app._step_done(True, "RX — готово")
        rx.assert_called_once()
        app.status.configure.assert_called_with(text="● готов", text_color=theme.SUCCESS)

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
                    text="● отменено" if ok else "● ошибка", text_color=theme.DANGER)

    def test_lock_during_final_step_does_not_cancel_completed_work(self):
        self.start(Mock(return_value=True))
        self.app.lock_vault()
        self.app._step_done(True, "RX — готово")
        self.app.status.configure.assert_called_with(text="● готов", text_color=theme.SUCCESS)
