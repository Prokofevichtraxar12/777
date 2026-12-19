"""Offline diagnostics including a fragmented, read-only Betaflight exchange."""

from functools import reduce
import json
from operator import xor
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from bench_msp import BOXIDS, RC, STATUS, Reader
from diagnostics import BlackBox, Passport, STEP_MS, radio_settings, twin
from devices import TRANSMITTERS, RECEIVERS


class Controller:
    def __init__(self):
        self.commands = []
        self.flags = 0
        self.channels = [1500, 1500, 1500, 1000, 1000] + [1000] * 7
        self.closed = False
        self.corrupt = False
        self.buffer = bytearray()

    def write(self, packet):
        command = packet[4]
        if packet != b"$M<\0" + bytes((command, command)):
            raise AssertionError("Expected an empty read request")
        self.commands.append(command)
        payload = {BOXIDS: bytes([1, 0, 27]), STATUS: struct.pack("<6xIB", self.flags, 0),
                   RC: struct.pack("<12H", *self.channels)}[command]
        data = bytes((len(payload), command)) + payload
        self.buffer.extend(b"$M>" + data + bytes([reduce(xor, data) ^ self.corrupt]))
        return len(packet)

    def read(self, size):
        data = self.buffer[:4]
        del self.buffer[:4]
        return data

    def close(self):
        self.closed = True


class BenchTests(unittest.TestCase):
    def test_read_only_msp_and_checksums(self):
        port = Controller()
        source = Reader(port)
        samples = [v for now in range(100) if (v := source.poll(now))]
        self.assertGreater(len(samples), 2)
        self.assertEqual(samples[0], tuple(port.channels))
        self.assertEqual(port.commands[:5], [BOXIDS, STATUS, RC, STATUS, RC])
        for fault in ("arm", "failsafe", "corrupt", "timeout"):
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                port = Controller()
                port.flags = {"arm": 2, "failsafe": 4}.get(fault, 0)
                port.corrupt = fault == "corrupt"
                source = Reader(port)
                for now in range(100):
                    source.poll(now * (601 if fault == "timeout" else 1))
            self.assertNotIn(RC, port.commands)

    def test_all_pairs_all_switches_and_radio_settings(self):
        for tx in TRANSMITTERS:
            for rx in RECEIVERS:
                for mode in ("Wide", "Hybrid"):
                    for ratio in (2, 4, 8, 16):
                        for ch in range(6, 13):
                            p = twin((tx, rx), {}, 7, mode, ratio, ch)
                            self.assertGreater(p["loss_ms"], p["aux_ms"])
                            self.assertGreaterEqual(p["reacquire_ms"], p["aux_ms"])
        p = twin(("tx12", "sb_nano"), {}, 7)
        self.assertEqual((p["sf"], p["rc_ms"], p["aux_ms"], p["loss_ms"]), (12, 286, 2286, 4571))
        with self.assertRaises(ValueError):
            twin(("sb_nano", "tx12"), {})
        for channel in [1, 5, 13, 16]:
            with self.assertRaises(ValueError):
                twin(("tx12", "bf_nano"), {"autotune_channel": channel})
        p = twin(("tx12", "sb_nano"), {}, 44)
        self.assertEqual((p["sf"], p["rc_ms"], p["aux_ms"], p["loss_ms"]), (9, 45, 364, 727))
        self.assertEqual(radio_settings({"autotune_enabled": False}), [0] * 7 + [50] + [0] * 4)
        self.assertEqual(radio_settings({"autotune_channel": 32})[0], 17)

    def test_time_and_snapshot_bounds(self):
        pair = "tx12", "sb_nano"
        cfg = {"snapshot": True}
        for ratio, rc_loss in [(4, 166.7), (8, 125), (16, 125)]:
            samples = [twin(pair, cfg, 24, "Hybrid", ratio, ch) for ch in range(6, 13)]
            self.assertTrue(all(p["snapshot"] and not p["priority"] for p in samples))
            self.assertEqual(samples[0]["rc_loss_ms"], rc_loss)
            self.assertAlmostEqual(samples[0]["margin_ms"], 150 - rc_loss)
            self.assertEqual([p["aux_ms"] for p in samples[:4]], [round(rc_loss)] * 4)
            self.assertTrue(all(p["reacquire_ms"] == samples[-1]["aux_ms"] for p in samples))
        self.assertFalse(twin(pair, cfg, 24, "Wide")["snapshot"])

    def test_three_hz_time_and_standard_telemetry(self):
        pair = "tx12", "sb_nano"
        for hz in (7, 14, 24, 44):
            self.assertEqual(twin(pair, {}, hz)["ratio"], 4)
        for mode, cfg in (("Wide", {}), ("Hybrid", {}), ("Hybrid", {"snapshot": True})):
            p = twin(pair, cfg, 3, mode)
            self.assertEqual((p["ratio"], p["sf"], p["rc_ms"]), (8, 12, 667))
            self.assertEqual((p["rc_loss_ms"], p["margin_ms"]), (1000, -850))
            self.assertEqual(twin(pair, cfg, 3, mode, 4)["rc_loss_ms"], 1333.3)
        with self.assertRaises(ValueError):
            radio_settings({"binding_rate": 3})

    def test_fast_switch_conservative_bound_is_hybrid_only(self):
        pair = "tx12", "bf_nano"
        self.assertEqual(twin(pair, {}), twin(pair, {"fast_mask": 2}))
        for ratio in (2, 4, 8, 16):
            p = twin(pair, {"fast_mask": 2}, 44, "Hybrid", ratio)
            self.assertTrue(p["priority"])
            self.assertGreater(p["aux_ms"], twin(pair, {}, 44, "Hybrid", ratio)["aux_ms"])
            self.assertGreater(p["loss_ms"], p["aux_ms"])
            self.assertEqual(p["aux_ms"], p["reacquire_ms"])

    def test_passport_requires_motion_and_stable_target(self):
        data = Controller().channels
        run = Passport(7)
        run.observe(0, data)
        self.assertEqual(run.changed, [None] * 12)
        for step, value in enumerate((1500, 2000, 1000)):
            start = 1000 * (step + 1)
            data[6] = value
            run.observe(start, data)
            run.observe(start + 199, data)
            self.assertEqual(len(run.steps), step)
            run.observe(start + 200, data)
            self.assertEqual(run.changed[6], start)
        self.assertEqual(run.result, "ok")
        for index in (3, 4):
            armed = data.copy()
            armed[index] = 1800
            with self.assertRaises(ValueError):
                Passport(7).observe(0, armed)

    def test_blackbox_replay_and_redaction(self):
        with tempfile.TemporaryDirectory() as tmp:
            box = BlackBox(tmp)
            for other in (0, 8):
                data = Controller().channels
                run = Passport(7)
                run.observe(0, data)
                if other:
                    data[other - 1] = 1900
                run.observe(10 if other else STEP_MS, data)
                self.assertEqual(run.result, "mapping" if other else "timeout")
                box.record(run.incident)
                box.record(run.incident)
            self.assertEqual(box.replay(), [[7, 1, 0, 0, 1], [7, 1, 0, 8, 0]])
            with patch("diagnostics.verdict", return_value="waiting"), self.assertRaises(ValueError):
                box.replay()
            box.path.write_text('[["unexpected"]]')
            with self.assertRaises(ValueError):
                box.replay()

    def test_blackbox_preserves_an_intervening_record(self):
        with tempfile.TemporaryDirectory() as tmp:
            first, second = BlackBox(tmp), BlackBox(tmp)
            read_cases = first._cases
            a, b = [7, 1, 0, 0, 1], [8, 1, 0, 0, 1]

            def read_and_interleave():
                cases = read_cases()
                second.record(b)
                return cases

            with patch.object(first, "_cases", side_effect=read_and_interleave):
                first.record(a)
            self.assertEqual(first.replay(), [b, a])

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_usb_wrong_switch_export_and_navigation_cleanup(self):
        import milstudio
        port = Controller()
        with (tempfile.TemporaryDirectory() as tmp, patch.object(milstudio, "app_dir", return_value=tmp),
              patch("backend.list_ports", return_value=["COM5"]),
              patch("bench_page.serial.Serial", return_value=port) as open_port):
            app = milstudio.MilStudio()

            def close_window():
                # Don't leave Tk callbacks for the next desktop test's event loop.
                for timer in app.tk.call("after", "info"):
                    app.tk.call("after", "cancel", timer)
                app.destroy()

            self.addCleanup(close_window)
            app._show("bench")
            page = app.pages["bench"]
            app.cfg.update(relay_enabled=True, relay_led_channel=7)
            page.start_usb()
            open_port.assert_not_called()
            self.assertIn("RELAY", page.message.cget("text"))
            app.cfg.update(relay_enabled=False)
            page.start_usb()
            for step in range(40):
                if page.run.values:
                    port.channels[7] = 2000
                if not page.active:
                    break
                page.after_cancel(page.timer)
                page._tick()
            self.assertTrue(port.closed)
            self.assertEqual(app.blackbox.replay(), [[7, 1, 0, 8, 0]])
            report = Path(tmp) / "passport.json"
            with patch("bench_page.filedialog.asksaveasfilename", return_value=str(report)):
                page.export()
            data = json.loads(report.read_text())
            self.assertEqual(data["result"], "mapping")
            self.assertNotIn("COM5", report.read_text())
            for name in ("vault.dat", "passport.json", "bench-cases.json", "settings.json", "pair.znfw"):
                destination = Path(tmp) / name
                if name != "settings.json" and not destination.exists():
                    destination.write_bytes(b"existing")
                original = destination.read_bytes() if destination.exists() else None
                with patch("bench_page.filedialog.asksaveasfilename", return_value=str(destination)):
                    page.export()
                if name == "settings.json":
                    self.assertFalse(destination.exists())
                else:
                    self.assertEqual(destination.read_bytes(), original)
            page.start_demo()
            self.assertTrue(page.active)
            app._show("devices")
            self.assertFalse(page.active)
            self.assertIsNone(page.timer)
