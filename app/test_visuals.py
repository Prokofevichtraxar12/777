"""Desktop interaction checks on a virtual display; no USB, network or user data."""

import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

import devices
import theme
from motion import mix, pulse


class VisualTests(unittest.TestCase):
    def test_palette_and_slow_pulse(self):
        self.assertEqual(mix(theme.BG_APP, theme.TEXT, 0).upper(), theme.BG_APP)
        self.assertEqual(mix(theme.BG_APP, theme.TEXT, 1).upper(), theme.TEXT)
        self.assertAlmostEqual(pulse(0), pulse(3.6))
        self.assertAlmostEqual(pulse(1.8), 1)
        self.assertAlmostEqual(pulse(3.6), 0)
        for name in ("studio", "tx0", "tx1", "tx2", "rx0", "rx1", "rx2"):
            self.assertIsNotNone(theme._source(name))

    def test_localized_search_preserves_hardware_identity(self):
        rows = devices.catalog(Path(__file__).resolve().parents[1])
        original = devices.search(rows, "rx", "SpeedyBee", "915MHz")
        self.assertTrue(original)
        self.assertEqual(original, devices.search(rows, "rx", "SpeedyBee", "915 МГц"))
        generic = devices.search(rows, "tx", "Универсальные")
        self.assertTrue(generic)
        self.assertFalse(any(d.preset for d in generic))
        self.assertEqual(generic, devices.search(rows, "tx", generic[0].vendor))


@unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
class DesktopVisualTests(unittest.TestCase):
    def setUp(self):
        import milstudio

        temp = self.enterContext(tempfile.TemporaryDirectory())
        self.enterContext(patch.object(milstudio, "app_dir", return_value=temp))
        self.enterContext(patch("backend.list_ports", return_value=[]))
        self.enterContext(patch("pages.list_ports", return_value=[]))
        self.app = app = milstudio.MilStudio()
        self.errors = []
        app.report_callback_exception = lambda *args: self.errors.append(args)
        self.addCleanup(self.assertFalse, self.errors)
        self.addCleanup(app.destroy)
        app.geometry("880x640")
        app.update()

    def test_motion_toggle_mid_turn_and_page_lifecycle(self):
        app = self.app
        page = app.pages["devices"]
        old = page.viewer
        self.assertIn(old, app.motion._active)
        self.assertTrue(page.next.winfo_viewable())
        self.assertTrue(page.key.winfo_viewable())
        self.assertEqual(page.port.get(), "")  # The visible hint is not a device.
        for button in app.nav_buttons.values():
            self.assertIsNotNone(button.cget("image"))
            self.assertTrue(button.winfo_viewable())
        page._rotate(-1)
        self.assertIsNotNone(old._slide)
        app.effects.toggle()
        self.assertFalse(app.motion.enabled)
        self.assertIsNone(old._slide)
        self.assertIsNone(app.motion._timer)
        self.assertEqual(page.angle, 2)
        page._rotate()
        self.assertEqual(page.angle, 0)
        page.change_role("rx")
        app.update()
        self.assertNotIn(old, app.motion._active)
        self.assertIsNone(app.motion._timer)
        app.effects.toggle()
        self.assertIn(page.viewer, app.motion._active)
        self.assertIsNotNone(app.motion._timer)
        app._show("vault")
        app._show("profiles")
        app.update()
        self.assertNotIn(page.viewer, app.motion._active)
        app.effects.toggle()
        self.assertIsNone(app.motion._timer)
        self.assertFalse(page.winfo_viewable())

    def test_progress_tracks_steps_not_log_text_or_elapsed_time(self):
        app = self.app
        app.runner = Mock(busy=False)
        app.runner.build.return_value = app.runner.seal.return_value = True
        app.vault = Mock(is_open=True)
        app.vault.keys.return_value = [{"label": "sample", "phrase": "test only"}]
        app.vault.firmware_key.return_value = bytes(32)
        app.cfg = {"binding_label": "sample"}
        app.pages["link"].key_var.set("sample")
        with patch.object(app, "_ensure_config", return_value=True):
            app.build("tx12")
        app.log("→ Сборка без ключа: tx12")
        app.update()
        self.assertIn("Этап 1 из 2", app.status.cget("text"))
        self.assertTrue(app.progress.winfo_viewable())
        app.effects.toggle()
        self.assertIsNone(app.motion._timer)
        app.log("100%")
        self.assertEqual(app.progress.step, 1)
        app._step_done(True, "собрано")
        self.assertEqual(app.progress.step, 2)
        app._step_done(False, "сбой")
        app.update()
        self.assertFalse(app.progress.winfo_viewable())
        self.assertEqual(app.progress.total, 0)
        self.assertEqual(app.status.cget("text_color"), theme.DANGER)

    def test_demo_animation_is_independent_of_the_reader_and_stops_on_exit(self):
        app = self.app
        app._show("bench")
        bench = app.pages["bench"]
        app.update()
        with patch("bench_page.serial.Serial") as serial, patch("bench_page.time.monotonic_ns", return_value=0) as clock:
            bench.start_demo()
            app.update_idletasks()
            self.assertTrue(bench.progress.winfo_viewable())
            self.assertEqual((bench.progress.step, bench.progress.total), (1, 3))
            self.assertEqual(bench.stop_button.cget("state"), "normal")
            app.effects.toggle()
            self.assertTrue(bench.active)
            for ms in (750, 970):
                clock.return_value = ms * 1_000_000
                bench.after_cancel(bench.timer)
                bench._tick()
            self.assertEqual(bench.progress.step, 2)
            self.assertIsNone(app.motion._timer)
            app._show("devices")
            app.update_idletasks()
            self.assertFalse(bench.active)
            self.assertIsNone(bench.timer)
            self.assertFalse(bench.progress.winfo_viewable())
            self.assertEqual(bench.progress.total, 0)
            self.assertIsNone(bench.report)
            serial.assert_not_called()

    def test_resize_preserves_draft_and_uart_wifi_choices(self):
        app = self.app
        app.effects.toggle()
        catalog = app.pages["devices"]
        flash = catalog.flash
        flash.port_vars["tx12"].set("COM11")
        flash.method_vars["sb_nano"].set("Wi-Fi")
        flash.addr_vars["sb_nano"].set("10.0.0.2")
        catalog.review()
        for width in (880, 1320, 880):
            app.geometry(f"{width}x640")
            app.update()
            self.assertTrue(flash.port_boxes["tx12"].winfo_viewable())
            self.assertFalse(flash.addr_entries["tx12"].winfo_viewable())
            self.assertTrue(flash.addr_entries["sb_nano"].winfo_viewable())
            self.assertFalse(flash.port_boxes["sb_nano"].winfo_viewable())
            self.assertEqual(flash.address("sb_nano"), "10.0.0.2")
            self.assertEqual(flash.selected_port("tx12"), "COM11")
        app._show("link")
        link = app.pages["link"]
        link.callsign_var.set("Draft")
        link.b1min.set(2420)
        values = link.collect()
        app.geometry("1320x800")
        app.update()
        self.assertEqual(link.collect(), values)
        self.assertEqual(values["band1_min"], 2420)
        self.assertEqual(values["callsign"], "Draft")
        self.assertFalse(app.cfg)
