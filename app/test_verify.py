"""VERIFY tests with an offline Betaflight USB peer (no serial hardware)."""

from functools import reduce
import json
from operator import xor
import os
import struct
import tempfile
import unittest
from unittest.mock import Mock, patch

from bench_msp import (ADJUSTMENT_RANGES, API_VERSION, BOXIDS, FC_VARIANT, FC_VERSION,
                       MODE_RANGES, MODE_RANGES_EXTRA, RC, RX_MAP, STATUS, Reader)
from diagnostics import BlackBox, Passport, STEP_MS, twin
from verify import analyze, describe, positions


class FC:
    def __init__(self):
        self.info = {
            API_VERSION: bytes((0, 1, 49)), FC_VARIANT: b"BTFL",
            FC_VERSION: bytes((26, 12, 2, 9)) + b"2026.12.2",
            RX_MAP: bytes((0, 1, 3, 2, 4, 5, 6, 7)),
            MODE_RANGES: bytes((0, 0, 32, 48, 1, 1, 16, 32, 0, 0, 0, 0)),
            MODE_RANGES_EXTRA: bytes((3, 0, 0, 0, 1, 0, 0, 0, 0, 0)),
            ADJUSTMENT_RANGES: bytes(300),
        }
        self.channels = [1500] * 3 + [1000] * 9
        self.buffer = bytearray()
        self.commands = []
        self.profile = self.flags = 0
        self.active_modes = ()
        self.closed = False

    def write(self, packet):
        command = packet[4]
        if (command not in (1, 2, 3, 34, 52, 64, 101, 105, 119, 238)
                or packet != b"$M<\0" + bytes((command, command))):
            raise AssertionError("Unexpected MSP request")
        data = {BOXIDS: bytes((1, 0, 27)), STATUS: struct.pack("<6xIB5x", self.flags, self.profile),
                RC: struct.pack("<12H", *self.channels), **self.info}[command]
        self.commands.append(command)
        length = len(data or b"")
        body = (struct.pack("<BBH", 255, command, length) if length >= 255
                else bytes((length, command))) + (data or b"")
        self.buffer.extend((b"$M!" if data is None else b"$M>") + body + bytes((reduce(xor, body),)))
        return len(packet)

    def read(self, size):
        result = self.buffer[:16]
        del self.buffer[:16]
        return result

    def close(self):
        self.closed = True


class VerifyTests(unittest.TestCase):
    def test_fragmented_jumbo_adjustments(self):
        port = FC()
        port.info[ADJUSTMENT_RANGES] = bytes(290) + bytes((0, 4, 20, 48, 5, 2, 0, 0, 0, 0))
        reader = Reader(port)
        for now in range(100):
            if reader.poll(now):
                if reader.info:
                    break
                reader.scan()
        self.assertEqual(reader.info, port.info)
        self.assertIn("ADJ#5", " ".join(analyze(reader, {}, 7)["conflicts"]))

    def test_fragmented_read_only_and_pid_change(self):
        port = FC()
        port.info[ADJUSTMENT_RANGES] = None
        port.flags = 1
        reader = Reader(port)
        for now in range(200):
            if reader.poll(now):
                if reader.info:
                    break
                reader.scan()
        self.assertEqual(reader.info, port.info)
        self.assertEqual(port.commands, [BOXIDS, STATUS, RC, *port.info, STATUS, RC])
        report = analyze(reader, {}, 7)
        self.assertEqual(report["active"], ["ANGLE"])
        self.assertTrue(report["unknown"])
        port.profile = 1
        with self.assertRaisesRegex(ValueError, "PID"):
            for now in range(200, 220):
                reader.poll(now)
        self.assertEqual(port.commands[-1], STATUS)
        reader.next = 200
        with self.assertRaises(ValueError):
            reader.poll(300)

    def test_version_ranges_adjustments_and_unknown(self):
        port = FC()
        audit = analyze(port, {}, 7)
        self.assertEqual(audit["version"], "2026.12.2")
        self.assertEqual(audit["api"], "1.49")
        self.assertEqual(audit["unknown"] + audit["conflicts"], [])
        self.assertEqual(len(audit["ranges"]), 2)
        self.assertIn("CH6 ANGLE 1300–1700", describe(audit))
        port.info[ADJUSTMENT_RANGES] = bytes(10) + bytes((0, 3, 10, 41, 9, 2, 0, 0, 0, 0))
        cfg = dict(relay_enabled=True, autotune_channel=6, txpower_enabled=True, txpower_channel=6)
        text = " ".join(analyze(port, cfg, 7)["conflicts"])
        for expected in ("AUTO_TUNE", "TX_POWER", "ANGLE", "RELAY", "ADJ#9", "CH7", "CH8"):
            self.assertIn(expected, text)
        port.info.update({FC_VERSION: b"\4\5\2", API_VERSION: bytes((0, 1, 46)),
                          ADJUSTMENT_RANGES: bytes(6)})
        self.assertEqual(analyze(port, {}, 7)["version"], "4.5.2")
        self.assertEqual(analyze(port, {}, 7)["unknown"], [])
        for command in port.info:
            with self.subTest(command=command), patch.dict(port.info, {command: b"\xff"}):
                self.assertTrue(analyze(port, {}, 7)["unknown"])

    def test_unsafe_arm_mapping_and_aux_remap(self):
        port = FC()
        self.assertTrue(analyze(port, {}, 6)["conflicts"])
        for arm in (bytes((0, 2, 32, 48)), bytes((0, 0, 0, 12)), bytes((0, 0, 16, 32))):
            with patch.dict(port.info, {MODE_RANGES: arm + port.info[MODE_RANGES][4:]}):
                self.assertIn("ARM", " ".join(analyze(port, {}, 7)["conflicts"]))
        port.info[RX_MAP] = bytes((0, 1, 3, 2, 4, 6, 5, 7))
        findings = analyze(port, dict(autotune_channel=7, dual_enabled=True), 9)
        self.assertIn("CUSTOM_FREQ2", " ".join(findings["conflicts"]))

    def test_unreachable_mode_depends_on_selected_codec(self):
        port = FC()
        modes = bytearray(port.info[MODE_RANGES])
        modes[5] = 4  # ANGLE on CH9 midpoint
        port.info[MODE_RANGES] = bytes(modes)
        self.assertFalse(analyze(port, {"snapshot": True}, 7)["conflicts"])  # Wide
        self.assertIn("CH9", " ".join(analyze(port, {}, 7, snapshot=True)["conflicts"]))
        modes[5] = 10  # CH15 carries LQ on this link
        port.info[MODE_RANGES] = bytes(modes)
        self.assertIn("CH15", " ".join(analyze(port, {}, None)["conflicts"]))

    def test_snapshot_motion_gap_and_replay(self):
        for ch in range(6, 13):
            self.assertEqual(positions(dict(snapshot=True, channel=ch)), 2 if ch == 9 else 3)
            self.assertEqual(positions(dict(snapshot=False, channel=ch)), 3)
        data = FC().channels
        run = Passport(9, 2)
        run.observe(0, data)
        self.assertEqual(run.targets, [2, 0])
        data[8] = 2000
        run.observe(10, data)
        run.observe(1010, data)
        self.assertFalse(run.steps)
        run.observe(1210, data)
        data[8] = 1000
        run.observe(1510, data)
        run.observe(1710, data)
        self.assertEqual(run.result, "ok")
        self.assertEqual(run.statistics()["max_msp_gap_ms"], 1000)
        self.assertEqual(run.statistics()["max_us"][8], 2000)
        with tempfile.TemporaryDirectory() as tmp:
            box = BlackBox(tmp)
            for start in (2000, 1000):
                run = Passport(9, 2)
                data[8] = start
                run.observe(0, data)
                run.observe(STEP_MS, data)
                box.record(run.incident)
            self.assertEqual(len(box.replay()), 2)
        data[8] = 1500
        with self.assertRaises(ValueError):
            Passport(9, 2).observe(0, data)
        Passport(9, 2).observe(0, data, monitor=True)


@unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
class VerifyPageTests(unittest.TestCase):
    def test_actions_report_invalidation_and_lab(self):
        import milstudio

        test_dir = self.enterContext(tempfile.TemporaryDirectory())
        self.enterContext(patch.object(milstudio, "app_dir", return_value=test_dir))
        self.enterContext(patch("backend.list_ports", return_value=["COM5"]))
        serial = self.enterContext(patch("bench_page.serial.Serial"))
        app = milstudio.MilStudio()

        def close():
            for timer in app.tk.call("after", "info"):
                app.tk.call("after", "cancel", timer)
            app.destroy()

        self.addCleanup(close)
        app._show("bench")
        page = app.pages["bench"]
        app.cfg.update(callsign="PRIVATE", binding_label="SECRET")
        clock = self.enterContext(patch("bench_page.time.monotonic_ns", return_value=0))

        def complete(move=False):
            for _ in range(250):
                if not page.active:
                    break
                if move and page.audit:
                    serial.return_value.channels[page.run.channel - 1] = 1000 + 500 * page.run.target
                clock.return_value += 20_000_000
                page.after_cancel(page.timer)
                page._tick()
            self.assertFalse(page.active)
            self.assertTrue(serial.return_value.closed)

        serial.return_value = FC()
        page.scan_usb()
        complete()
        self.assertEqual(page.report["result"], "statistics")
        self.assertFalse(page.report["steps"])
        for token in ("SECRET", "PRIVATE", "COM5"):
            self.assertNotIn(token, json.dumps(page.report))
        app.cfg["autotune_channel"] = 6
        page.refresh()
        self.assertIsNone(page.report)
        serial.return_value = FC()
        page.start_usb()
        complete()
        self.assertEqual(page.report["result"], "conflict")
        self.assertNotIn("Шаг", page.message.cget("text"))
        app.cfg["autotune_channel"] = 17
        serial.return_value = FC()
        serial.return_value.info[MODE_RANGES] = None
        page.start_usb()
        complete()
        self.assertEqual(page.report["result"], "unknown")
        serial.return_value = FC()
        page.start_usb()
        app.cfg.update(snapshot=True)
        complete()
        self.assertIsNone(page.report)
        page.selectors[1].set("Hybrid")
        page.selectors[3].set("CH9")
        model = dict(twin(("tx12", "sb_nano"), {}, channel=9), snapshot=True,
                     rc_loss_ms=200, margin_ms=-50)
        serial.return_value = FC()
        with patch("bench_page.twin", return_value=model):
            page.start_usb()
            for phrase in ("SNAPSHOT", "двухпозиционный", "-50", "порог превышен"):
                self.assertIn(phrase, page.summary.cget("text"))
            complete(move=True)
            self.assertEqual(page.report["result"], "ok")
            self.assertEqual(len(page.report["steps"]), 2)
        lab = Mock()
        with patch.dict("sys.modules", radio_lab=lab):
            page._lab()
            lab.open_lab.assert_called_once_with(page)
