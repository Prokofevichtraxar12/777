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
        self.box_ids = bytes((1, 0, 27, 13))
        self.profile = self.flags = 0
        self.active_modes = ()
        self.closed = False

    def write(self, packet):
        command = packet[4]
        if (command not in (1, 2, 3, 34, 52, 64, 101, 105, 119, 238)
                or packet != b"$M<\0" + bytes((command, command))):
            raise AssertionError("Unexpected MSP request")
        data = {BOXIDS: self.box_ids, STATUS: struct.pack("<6xIB5x", self.flags, self.profile),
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
    def test_status_and_rc_must_finish_within_one_timeout(self):
        for rc_request, rc_reply in ((2530, None), (600, 615), (600, 614)):
            with self.subTest(request=rc_request, reply=rc_reply):
                port = FC()
                reader = Reader(port)
                for now in (0, 15, 30):  # BOXIDS, then a fragmented STATUS
                    self.assertIsNone(reader.poll(now))
                self.assertEqual(port.commands, [BOXIDS, STATUS])
                self.assertEqual(reader.next, RC)
                if rc_reply is None:
                    with self.assertRaisesRegex(ValueError, "MSP"):
                        reader.poll(rc_request)
                    self.assertNotIn(RC, port.commands)
                    continue
                self.assertIsNone(reader.poll(rc_request))
                self.assertEqual(port.commands[-1], RC)
                if rc_reply == 615:  # 600 ms from STATUS request, not its last byte
                    with self.assertRaisesRegex(ValueError, "MSP"):
                        reader.poll(rc_reply)
                else:
                    self.assertEqual(reader.poll(rc_reply), tuple(port.channels))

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

    def test_mode_links_use_permanent_ids_even_without_an_aux_range(self):
        port = FC()
        # Third row is link-only: BEEPER follows ANGLE, even when neither
        # mode is set in STATUS. A zero link on the other rows means none.
        port.info[MODE_RANGES] = port.info[MODE_RANGES][:8] + bytes((13, 0, 0, 0))
        extra = bytes((3, 0, 0, 0, 1, 0, 0, 13, 0, 1))
        port.info[MODE_RANGES_EXTRA] = extra
        audit = analyze(port, {}, 7)
        self.assertEqual(audit["links"], ["BEEPER ← ANGLE"])
        self.assertFalse(audit["unknown"] + audit["conflicts"])
        for ids in (None, bytes((0, 27, 13)), bytes((1, 0, 27))):
            with self.subTest(box_ids=ids), patch.object(port, "box_ids", ids):
                self.assertTrue(analyze(port, {}, 7)["unknown"])
        # An unknown permanent ID can't be resolved even if the FC lists it.
        port.box_ids += b"\xff"
        for invalid in (None, extra[:-1], extra[:-1] + b"\xff",
                        bytes((3, 0, 0, 0, 1, 0, 255, 13, 0, 0))):
            with self.subTest(extra=invalid), patch.dict(port.info, {MODE_RANGES_EXTRA: invalid}):
                audit = analyze(port, {}, 7)
                self.assertTrue(audit["unknown"])
                self.assertFalse(audit["candidates"])
        port.info[MODE_RANGES] = port.info[MODE_RANGES][:8] + bytes((255, 0, 0, 0))
        port.info[MODE_RANGES_EXTRA] = extra[:7] + bytes((255, 0, 1))
        self.assertTrue(analyze(port, {}, 7)["unknown"])

    def test_tx_only_power_switch_does_not_block_unrelated_aux(self):
        port = FC()
        for ch in range(13, 17):
            cfg = dict(txpower_enabled=True, txpower_channel=ch, txpower_p1=25, txpower_p2=100)
            with self.subTest(channel=ch):
                audit = analyze(port, cfg, 7)
                self.assertEqual(audit["assignments"], {ch: ["TX_POWER"]})
                self.assertFalse(audit["unknown"] + audit["conflicts"])
                self.assertIn(7, audit["candidates"])
        self.assertTrue(analyze(port, dict(cfg, txpower_channel=7), 7)["conflicts"])
        self.assertTrue(analyze(port, dict(relay_enabled=True, relay_led_channel=13), 7)["conflicts"])
        for invalid in (dict(cfg, txpower_channel=17), dict(relay_enabled=True, relay_led_channel=17)):
            audit = analyze(port, invalid, 7)
            self.assertTrue(audit["conflicts"])
            self.assertFalse(audit["candidates"])

    def test_saved_snapshot_switches_must_match_their_position_counts(self):
        for settings in (
                dict(autotune_channel=9),
                dict(autotune_channel=9, dual_enabled=True, band1_min=2400, band1_max=2430,
                     band2_min=2455, band2_max=2480),
                dict(relay_enabled=True, relay_led_channel=9, relay_led_pos=31),
                dict(relay_enabled=True, relay_led_channel=8, relay_led_pos=21)):
            cfg = dict(settings, snapshot=True)
            for channel in (7, None):
                with self.subTest(settings=settings, channel=channel):
                    audit = analyze(FC(), cfg, channel, snapshot=True)
                    self.assertIn("SNAPSHOT", " ".join(audit["conflicts"]))
                    self.assertFalse(audit["candidates"])
                    self.assertNotIn("binding_phrase", cfg)
        for ch, code in ((9, 21), (8, 31)):
            cfg = dict(snapshot=True, relay_enabled=True, relay_led_channel=ch, relay_led_pos=code)
            audit = analyze(FC(), cfg, 7, snapshot=True)
            self.assertFalse(audit["conflicts"])
            self.assertIn(7, audit["candidates"])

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
    def _bench(self):
        import milstudio

        test_dir = self.enterContext(tempfile.TemporaryDirectory())
        self.enterContext(patch.object(milstudio, "app_dir", return_value=test_dir))
        ports = self.enterContext(patch("backend.list_ports", return_value=["COM5"]))
        self.enterContext(patch("pages.list_ports", ports))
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
        return app, page, serial, clock

    def _tick(self, page, clock, ms=15):
        clock.return_value += ms * 1_000_000
        page.after_cancel(page.timer)
        page._tick()

    def _complete(self, page, serial, clock, *, move=False):
        for _ in range(250):
            if not page.active:
                break
            if move and page.audit:
                serial.return_value.channels[page.run.channel - 1] = 1000 + 500 * page.run.target
            self._tick(page, clock, 20)
        self.assertFalse(page.active)
        self.assertTrue(serial.return_value.closed)

    def test_monitor_excludes_guard_samples_and_inventory_pause(self):
        _, page, serial, clock = self._bench()
        port = serial.return_value = FC()
        port.channels[8] = 1900
        page.scan_usb()
        for _ in range(250):
            if not page.active:
                break
            if page.run.samples == 2 and not page.audit:
                port.channels[8] = 1000
            self._tick(page, clock)
        self.assertTrue(port.closed)
        self.assertEqual(page.report["result"], "statistics")
        stats = page.report["statistics"]
        # Guard samples at 60 and 120 ms. Inventory ends before the first
        # measured RC at 600 ms; the next 34 samples arrive 60 ms apart.
        self.assertEqual(stats["duration_ms"], 2040)
        self.assertEqual(stats["samples"], 35)
        self.assertEqual(stats["max_msp_gap_ms"], 60)
        self.assertEqual((stats["min_us"][8], stats["max_us"][8]), (1000, 1000))
        self.assertIsNone(page.run.changed[8])
        self.assertNotIn("1900", page.channels[8].cget("text"))

    def test_monitor_still_rejects_unsafe_guard_samples(self):
        _, page, serial, clock = self._bench()
        port = serial.return_value = FC()
        port.channels[4] = 1900
        page.scan_usb()
        self._complete(page, serial, clock)
        self.assertEqual(port.commands, [BOXIDS, STATUS, RC])
        self.assertIsNone(page.report)
        self.assertIn("ARM", page.message.cget("text"))

    def test_changed_or_removed_port_clears_previous_pass(self):
        app, page, serial, clock = self._bench()
        for method in ("manual", "refresh", "removed"):
            with self.subTest(method=method):
                page.port.set("COM5")
                serial.return_value = FC()
                page.start_usb()
                self._complete(page, serial, clock, move=True)
                self.assertEqual(page.report["result"], "ok")
                with patch("backend.list_ports", return_value=["COM5", "COM9"]):
                    page._ports()
                page.port.set("COM5")
                app.update_idletasks()
                self.assertIsNotNone(page.report)
                if method == "manual":
                    page.port.set("COM9")
                else:
                    with patch("backend.list_ports", return_value=["COM9"] if method == "refresh" else []):
                        page._ports()
                app.update_idletasks()
                self.assertEqual(page.port.get(), "" if method == "removed" else "COM9")
                self.assertIsNone(page.report)
                self.assertIsNone(page.run)
                self.assertFalse(page.evidence.cget("text"))
                self.assertFalse(page.stats.cget("text"))
                self.assertIn("Повторите VERIFY", page.message.cget("text"))
                for field in page.channels:
                    self.assertNotIn("мкс", field.cget("text"))

    def test_incompatible_snapshot_blocks_aux_prompts_without_the_vault(self):
        app, page, serial, clock = self._bench()
        app.cfg.update(snapshot=True, autotune_channel=9)
        page.selectors[1].set("SNAPSHOT")
        serial.return_value = FC()
        with patch.object(app, "vault_phrase", side_effect=AssertionError("Unexpected vault access")):
            page.start_usb()
            self._complete(page, serial, clock, move=True)
        self.assertEqual(page.report["result"], "conflict")
        self.assertFalse(page.report["steps"])
        self.assertNotIn("Шаг", page.message.cget("text"))
        self.assertIn("SNAPSHOT: CH9", page.evidence.cget("text"))
        for token in ("PRIVATE", "SECRET", "binding_phrase"):
            self.assertNotIn(token, json.dumps(page.report))

    def test_stale_status_cannot_prompt_or_complete_monitor(self):
        _, page, serial, clock = self._bench()
        for monitor in (False, True):
            with self.subTest(monitor=monitor):
                page.stop()
                port = serial.return_value = FC()
                (page.scan_usb if monitor else page.start_usb)()
                for _ in range(100):
                    if (page.reader.info and page.reader.next == RC and page.reader.pending is None
                            and bool(page.audit) == monitor):
                        break
                    self._tick(page, clock)
                else:
                    self.fail("Expected a disarmed STATUS after inventory")
                self.assertEqual(port.commands[-1], STATUS)
                port.flags = 1 << port.box_ids.index(27)  # FAILSAFE while the UI was paused
                self._tick(page, clock, 2500)
                self.assertTrue(port.closed)
                self.assertEqual(port.commands[-1], STATUS)
                self.assertIsNone(page.report)
                self.assertNotIn("Шаг", page.message.cget("text"))
                self.assertIn("MSP", page.message.cget("text"))

    def test_rc_expiring_during_read_is_not_observed(self):
        _, page, serial, clock = self._bench()
        port = serial.return_value = FC()
        read = port.read

        def slow_read(size):
            data = read(size)
            if port.commands[-1] == RC and not port.buffer:
                clock.return_value += 600_000_000
            return data

        port.read = slow_read
        page.start_usb()
        for _ in range(10):
            if not page.active:
                break
            self._tick(page, clock)
        self.assertTrue(port.closed)
        self.assertEqual(port.commands, [BOXIDS, STATUS, RC])
        self.assertEqual(page.run.samples, 0)
        self.assertIsNone(page.report)

    def test_preflight_position_change_cannot_start_a_hold(self):
        _, page, serial, clock = self._bench()
        for after_samples, initial, moved in ((1, 1200, 1400), (2, 1600, 1800)):
            with self.subTest(after_samples=after_samples):
                port = serial.return_value = FC()
                port.channels[6] = initial
                page.start_usb()
                for _ in range(100):
                    if not page.active or page.audit:
                        break
                    if page.run.samples == after_samples:
                        port.channels[6] = moved
                    self._tick(page, clock, 8)
                self.assertTrue(port.closed)
                self.assertIn("AUX изменился", page.message.cget("text"))
                self.assertFalse(page.run.steps)
                self.assertIsNone(page.run.held_since)
                self.assertIsNone(page.report)

    def test_actions_report_invalidation_and_lab(self):
        app, page, serial, clock = self._bench()

        serial.return_value = FC()
        page.scan_usb()
        self._complete(page, serial, clock)
        self.assertEqual(page.report["result"], "statistics")
        self.assertFalse(page.report["steps"])
        for token in ("SECRET", "PRIVATE", "COM5"):
            self.assertNotIn(token, json.dumps(page.report))
        app.cfg["autotune_channel"] = 6
        page.refresh()
        self.assertIsNone(page.report)
        serial.return_value = FC()
        page.start_usb()
        self._complete(page, serial, clock)
        self.assertEqual(page.report["result"], "conflict")
        self.assertNotIn("Шаг", page.message.cget("text"))
        app.cfg["autotune_channel"] = 17
        for command, data in ((MODE_RANGES, None), (MODE_RANGES_EXTRA, bytes((3, 0, 0, 0, 1, 0, 255, 0, 0, 0)))):
            serial.return_value = FC()
            serial.return_value.info[command] = data
            page.start_usb()
            self._complete(page, serial, clock)
            self.assertEqual(page.report["result"], "unknown")
            self.assertNotIn("Шаг", page.message.cget("text"))
        serial.return_value = FC()
        page.start_usb()
        app.cfg.update(snapshot=True)
        self._complete(page, serial, clock)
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
            self._complete(page, serial, clock, move=True)
            self.assertEqual(page.report["result"], "ok")
            self.assertEqual(len(page.report["steps"]), 2)
        lab = Mock()
        with patch.dict("sys.modules", radio_lab=lab):
            page._lab()
            lab.open_lab.assert_called_once_with(page)
