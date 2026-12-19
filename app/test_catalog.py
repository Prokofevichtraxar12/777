"""Offline checks for the Atlas catalogue and its hand-off to the flasher."""

import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import devices

ROOT = Path(__file__).resolve().parents[1]


class CatalogTest(unittest.TestCase):
    def test_search_keeps_roles_and_frequency_variants_separate(self):
        rows = devices.catalog(ROOT)
        self.assertEqual(len(rows), len({d.target for d in rows}))
        self.assertEqual([d.preset for d in rows if d.preset], devices.DEVICE_ORDER)
        nano = devices.search(rows, "rx", "SpeedyBee", "nANo")
        self.assertEqual({d.band: d.preset for d in nano},
                         {"2,4 ГГц": "sb_nano", "900 МГц": ""})
        self.assertEqual(devices.search(rows, "tx", "SpeedyBee", "nano"), [])
        boxer, = devices.search(rows, "tx", query="boxer radiomaster")
        self.assertFalse(boxer.preset)

    def test_missing_or_broken_catalog_keeps_presets(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "firmware" / "hardware" / "targets.json"
            path.parent.mkdir(parents=True)
            for content in (None, "{", "[]", '{"unknown": {"tx_2400": {}}}'):
                if content is not None:
                    path.write_text(content, encoding="utf-8")
                self.assertEqual([d.preset for d in devices.catalog(temp)], devices.DEVICE_ORDER)


@unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
class DesktopCatalogTest(unittest.TestCase):
    def test_catalog_to_review(self):
        import milstudio
        with tempfile.TemporaryDirectory() as temp, patch.object(milstudio, "app_dir", return_value=temp):
            app = milstudio.MilStudio()
            self.addCleanup(app.destroy)
            app.geometry("880x640")
            app.update()
            page = app.pages["devices"]
            tx = page.selected["tx"]
            rx = page.selected["rx"]
            self.assertTrue(page.next.winfo_ismapped())
            page._rotate()
            self.assertEqual(page.angle, 1)
            page.change_role("rx")
            self.assertEqual(page.angle, 0)
            other = next(d for d in page.rows if d.band == "900 МГц")
            page.choose(other)
            self.assertEqual(page.selected["tx"], tx)
            self.assertEqual(page.next.cget("state"), "disabled")
            page.review()
            app.update()
            self.assertTrue(page.browser.winfo_viewable())
            self.assertFalse(page.flash.winfo_viewable())
            self.assertEqual(page.selected_pair(), ("tx12", ""))
            app._show("bench")
            bench = app.pages["bench"]
            self.assertIn("Выберите поддерживаемые TX и RX", bench.summary.cget("text"))
            bench.start_demo()
            self.assertFalse(bench.active)
            with patch.object(app, "_ensure_config") as check:
                app.flash_pair(page.flash)
                app.check_pair()
                check.assert_not_called()

            app._show("devices")
            page.choose(rx)
            app._show("bench")
            self.assertIsNotNone(bench.refresh())
            app._show("devices")
            page.flash.method_vars["sb_nano"].set("WiFi")
            page.flash.addr_vars["sb_nano"].set("10.0.0.2")
            page.change_role("tx")
            with patch("pages.list_ports", return_value=["COM8"]):
                page.flash.refresh_ports("tx12")
            page.next.invoke()
            app.update()
            self.assertTrue(page.flash.winfo_viewable())
            self.assertTrue(page.flash.use_wifi("sb_nano"))
            self.assertEqual(page.flash.address("sb_nano"), "10.0.0.2")
            self.assertEqual(page.flash.selected_port("tx12"), "COM8")
            self.assertFalse(page.flash.use_wifi("tx12"))
            page.show_catalog()
            page._apply_profile("SWITCH по CH7")
            self.assertTrue(app.pages["link"].dual_var.get())
            self.assertFalse((Path(temp) / "settings.json").exists())
            app._show("devices")
            self.assertEqual(page.profile.get(), "Выберите профиль")
            self.assertEqual(page.flash.selected_port("tx12"), "COM8")
            self.assertEqual(page.flash.address("sb_nano"), "10.0.0.2")


if __name__ == "__main__":
    unittest.main()
