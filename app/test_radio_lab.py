"""Synthetic local /zn-trace fixtures; no devices, network, settings or keys."""

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import radio_lab
from lab_scan import scan
from lab_trace import blackbox, load, parse, replay, save_incident


def journal(role="RX", n=24, start=0, clock=0, rate=24, noise=-97):
    rows = []
    for i in range(start, start + n):
        rows.append([(clock + round(1000 * i / rate)) % 2**32, (252 + i) % 256, rate, 4,
                     1, i // 2 % 6, noise if role == "RX" else -128, 15])
    return dict(version=1, role=role, first_hz=2400400000, step_hz=1000000,
                channels=80, total=n, events=rows)


class LabTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def write(self, data, name="log.json"):
        path = self.root / name
        path.write_text(json.dumps(data), encoding="utf-8")
        return path

    def cli(self, *args):
        out, err = StringIO(), StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = radio_lab.main(list(map(str, args)))
        return code, out.getvalue(), err.getvalue()

    def test_schema_range_role_and_length_checks(self):
        obj = journal(n=256)
        obj["total"] = 2**32 - 1
        self.assertEqual(parse(obj).export(), obj)
        for changes in (dict(role="RX2"), dict(total=True), dict(total=2**32), dict(total=1),
                        dict(version=1.0), dict(channels=256), dict(first_hz=0),
                        dict(events=None), dict(uid="not-exportable")):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                parse(dict(obj, **changes))
        for i, value in enumerate((-1, 256, 50, 3, 7, 80, -129, 65536)):
            bad = journal()
            bad["events"][0][i] = value
            with self.subTest(index=i), self.assertRaises(ValueError):
                parse(bad)
        for kind in (0, 6, True, 1.0, "1"):
            bad = journal("TX")
            bad["events"][0][4] = kind
            with self.assertRaises(ValueError):
                parse(bad)
        bad = journal()
        bad["events"][2][0] = 10
        with self.assertRaises(ValueError):
            parse(bad)

    def test_read_errors_and_no_private_data_in_reports(self):
        path = self.write(dict(journal(), password="private"), "private.json")
        code, out, err = self.cli("blackbox", path, "--save", self.root / "case.json")
        self.assertEqual(code, 2)
        self.assertNotIn("private", out + err)
        self.assertFalse((self.root / "case.json").exists())
        for data in (b"\xff", b"x" * 65537, b"[" * 2000, b'{"total":5,"total":6}'):
            path.write_bytes(data)
            with self.assertRaises(ValueError):
                load(path)

    def test_empty_and_short_solo_with_peak_and_wrap(self):
        empty = blackbox([parse(journal(n=0))])
        self.assertFalse(empty["usable"])
        self.assertIsNone(empty["reports"]["RX"]["max_interval_ms"])
        obj = journal(rate=7, n=6, clock=2**32 - 500)
        for row, kind in zip(obj["events"], [1, 5, 2, 6, 1, 0]):
            row[4] = kind
            row[7] = 65535
        t = parse(obj)
        result = blackbox([t])
        rx = result["reports"]["RX"]
        self.assertIsNone(rx["max_age_ms"])
        self.assertEqual(rx["peaks"], [dict(start=1, end=5, ms=571, complete=True, discontinuity=False,
                                            causes=dict(reserved=1, sync=1, partial=1))])
        self.assertEqual(rx["loss_reasons"], {"unpaired": 1})
        self.assertEqual(rx["breaks"], [])
        text = radio_lab.blackbox_text([t], result)
        self.assertIn("571 мс", text)
        self.assertIn("возраст готовой команды: —", text)
        self.assertNotIn("65535", text)
        obj["events"][3][0] += 1
        obj["events"][3][1] = 0
        self.assertTrue(blackbox([parse(obj)])["reports"]["RX"]["peaks"][0]["discontinuity"])

    def test_three_hz_saturated_age_is_a_lower_bound_on_v1_replay(self):
        obj = journal(rate=3, n=256)
        obj["events"][0][7] = 0
        for row in obj["events"][1:]:
            row[4], row[7] = 0, min(row[0], 65534)
        # Fixed v1 report: the wire value must still compare equal on replay.
        rx = dict(total=256, retained=256, kinds=[255, 1] + [0] * 8, max_age_ms=65534,
                  max_interval_ms=None, breaks=[], loss_reasons={"unpaired": 255},
                  peaks=[dict(start=1, end=256, ms=85000, complete=False,
                              causes={"unpaired": 255}, discontinuity=False)])
        expected = dict(usable=True, alignment={"status": "single"}, reports={"RX": rx})
        case = self.write(dict(incident=1, traces=[obj], expected=expected))
        code, text, err = self.cli("replay", case, "--text")
        self.assertEqual((code, err), (0, ""))
        self.assertIn("возраст готовой команды: ≥65534 мс", text)
        self.assertNotIn("до 65534 мс", text)
        self.assertIn("≥65534", text.splitlines()[-1])

    def test_unknown_age_does_not_mask_exact_ages(self):
        obj = journal("TX", n=2)
        obj["events"][0][7] = 65535
        for age in (0, 65533):
            obj["events"][1][7] = age
            trace = parse(obj)
            text = radio_lab.blackbox_text([trace], blackbox([trace]))
            self.assertIn(f"возраст входа пульта: до {age} мс", text)
            self.assertEqual(text.splitlines()[-2].split()[-2], "—")
            self.assertEqual(text.splitlines()[-1].split()[-2], str(age))

    def test_open_pause_is_not_a_complete_interval(self):
        obj = journal(n=6)
        for row in obj["events"][1:]:
            row[4] = 0
        result = blackbox([parse(obj)])["reports"]["RX"]
        self.assertIsNone(result["max_interval_ms"])
        self.assertFalse(result["peaks"][0]["complete"])
        self.assertEqual(result["peaks"][0]["causes"], {"unpaired": 5})

    def test_three_hz_scan_accepts_real_slot_spacing(self):
        logs = []
        for start in (0, 300):
            obj = journal(n=48, start=start, rate=3)
            for row in obj["events"]:
                row[3] = 8
                if row[1] % 8 == 0:
                    row[4], row[6] = 5, -128
            logs.append(parse(obj))
        self.assertTrue(scan(logs)["usable"])

    def test_alignment_shifted_clocks_nonce_wrap_and_loss_explanations(self):
        tx = journal("TX", n=22, clock=27000)
        rx = journal(start=3, clock=2**32 - 1000)
        for i, kind in enumerate((7, 8, 9, 1, 1, 1)):
            tx["events"][i + 3][4] = kind
            rx["events"][i][4] = 0
        rx["events"][3][5] = 255
        rx["events"][4][5] = 79
        rx["events"][-1][4] = 0
        traces = [parse(rx), parse(tx)]
        result = blackbox(traces)
        self.assertEqual(result["alignment"], dict(status="estimated", anchors=13, runner_up=0,
                                                    tx_minus_rx=3, overlap=19))
        self.assertEqual(result["reports"]["RX"]["loss_reasons"],
                         dict(stale=1, lbt=1, write=1, unknown_channel=1,
                              frequency=1, reception=1, unpaired=1))
        self.assertIn("пропустил передачу по LBT", radio_lab.blackbox_text(traces, result))

    def test_inhibited_rx_requires_matching_rc_but_is_not_an_anchor(self):
        rx = journal(n=6)
        rx["events"][2][4] = 6
        rx["events"][3][4] = 0
        rx_path = self.write(rx, "RX.json")
        for kind, channel, valid in ((1, 1, True), (1, 255, True), (1, 2, False),
                                     (3, 1, False), (8, 1, False)):
            with self.subTest(kind=kind, channel=channel):
                tx = journal("TX", n=6)
                tx["events"][2][4:6] = kind, channel
                code, out, _ = self.cli("blackbox", self.write(tx), rx_path, "--strict")
                result = json.loads(out)
                self.assertEqual(result["alignment"]["anchors"], 4)
                self.assertEqual(result["alignment"]["status"], "estimated" if valid else "inconsistent")
                self.assertEqual(result["reports"]["RX"]["loss_reasons"],
                                 {"reception": 1} if valid else {"unpaired": 1})
                self.assertEqual(code, 0 if valid else 1)

    def test_alignment_abstains_on_short_ambiguous_and_inconsistent_data(self):
        tx = parse(journal("TX", n=6))
        for obj, status in ((journal(n=3), "insufficient"), (journal(n=6), "inconsistent"),
                            (journal(n=12), "ambiguous")):
            if status == "ambiguous":
                for a, b in zip(obj["events"][:6], obj["events"][6:]):
                    b[1:] = a[1:]
            elif status == "inconsistent":
                obj["events"][-1][0] += 22
            result = blackbox([tx, parse(obj)])
            self.assertFalse(result["usable"])
            self.assertEqual(result["alignment"]["status"], status)
        with self.assertRaises(ValueError):
            blackbox([tx, tx])

    def test_incident_regression_and_exclusive_creation(self):
        paths = [self.write(journal(role), role + ".json") for role in ("TX", "RX")]
        case = self.root / "case.json"
        code, out, _ = self.cli("blackbox", *paths, "--save", case)
        self.assertEqual(code, 0)
        self.assertEqual(self.cli("replay", case), (0, out, ""))
        self.assertNotIn(str(self.root), case.read_text())
        traces, result = replay(case)
        self.assertEqual(result, json.loads(out))
        with self.assertRaises(FileExistsError):
            save_incident(case, traces)
        for name in ("settings.json", "BENCH-CASES.json", "foo.dat"):
            with self.assertRaises(ValueError):
                save_incident(self.root / name, traces)
        with patch("lab_trace._alignment", return_value=dict(status="ambiguous")):
            self.assertEqual(self.cli("replay", case)[0], 2)
        obj = json.loads(case.read_text())
        obj["expected"]["usable"] = 1
        self.assertEqual(self.cli("replay", self.write(obj))[0], 2)

    def test_scan_frequency_matching_noise_and_loss(self):
        logs = [journal(n=32, clock=i * 3000, noise=n) for i, n in enumerate((-99, -94, -93, -98))]
        for run in logs[1:3]:
            for row in run["events"][::4]:
                row[4] = 0
        for run in logs:
            for i, row in enumerate(run["events"]):
                row[5] = i // 2 % 8
                if row[5] == 0:
                    row[6] = -128
                if row[5] == 1:
                    row[4] = 5
                if row[5] == 2:
                    row[4] = 6
        result = scan(list(map(parse, logs)))
        self.assertTrue(result["usable"])
        noise, loss = result["noise_dbm"], result["loss_pct"]
        self.assertEqual([row["hz"] for row in noise["rows"]],
                         [2403400000, 2404400000, 2405400000, 2406400000, 2407400000])
        self.assertEqual((noise["ba"], noise["aa"], noise["bb_spread"]), (5, 1, 1))
        self.assertEqual(loss["ba"], 25)
        self.assertIn("B − A", radio_lab.scan_text(result))

    def test_scan_compares_loss_scatter_before_rounding(self):
        # A/A: 10.00235 p.p. rounds to 10.00. B/B: even rounding just the
        # channel differences reduces their 10.00136 p.p. mean to 10.00.
        for counts, spread, warnings in (
                ([(1, 8), (1, 8), (1, 13), (3, 41)], "aa_spread", ["scatter"]),
                ([(1, 8), (1, 12), (2, 17), (2, 27)], "bb_spread", ["scatter"]),
                ([(1, 10)] * 4, "aa_spread", [])):
            with self.subTest(counts=counts):
                trials = [(ch, i < losses) for ch, (losses, n) in enumerate(counts) for i in range(n)]
                runs = (False, True) if spread == "aa_spread" else (False, False, True, False)
                logs = []
                for index, lossy in enumerate(runs):
                    obj = journal(n=len(trials), clock=index * 5000)
                    for row, (channel, lost) in zip(obj["events"], trials):
                        row[5] = channel
                        if lossy and lost:
                            row[4] = 0
                    logs.append(parse(obj))
                result = scan(logs)
                self.assertTrue(result["noise_dbm"]["usable"])
                self.assertEqual(result["loss_pct"][spread], 10.0)
                self.assertEqual(result["loss_pct"]["warnings"], warnings)
                self.assertEqual(result["loss_pct"]["usable"], not warnings)
                self.assertEqual(result["usable"], not warnings)

    def test_scan_quality_control_and_unpaired_channels(self):
        a, b = journal(), journal(clock=2000, noise=-87)
        result = scan([parse(a), parse(b)])
        self.assertFalse(result["usable"])
        self.assertTrue(result["loss_pct"]["usable"])
        self.assertIn("scatter", result["noise_dbm"]["warnings"])
        self.assertNotIn("ba", result["noise_dbm"])
        for row in b["events"]:
            row[5] += 5
        noise = scan([parse(a), parse(b)])["noise_dbm"]
        self.assertEqual(noise["matched"], [4, 4])
        self.assertIn("small", noise["warnings"])
        self.assertIn("coverage", noise["warnings"])
        b.update(first_hz=2103125000, channels=96, step_hz=6250000)
        result = scan([parse(a), parse(b)])
        self.assertIn("grid", result["warnings"])
        self.assertEqual(result["loss_pct"]["rows"], [])

    def test_scan_rejects_tx_and_marks_repeated_or_mixed_runs(self):
        a = parse(journal())
        self.assertIn("overlap", scan([a, a])["warnings"])
        self.assertIn("mode", scan([a, parse(journal(rate=44))])["warnings"])
        with self.assertRaises(ValueError):
            scan([a, parse(journal("TX"))])
        paths = [self.write(journal(clock=i * 1000), f"{i}.json") for i in range(2)]
        self.assertEqual(self.cli("scan", *paths, "--strict")[0], 0)
        self.assertEqual(self.cli("scan", paths[0], paths[0], "--strict")[0], 1)
        self.assertIn("A/A", self.cli("scan", *paths, "--text")[1])

    def test_scan_missing_rssi_and_unequal_run_lengths(self):
        a = parse(journal(n=72))
        b = journal(n=72, clock=10000)
        for row in b["events"][24:]:
            row[6] = -128
        result = scan([a, parse(b)])
        self.assertIn("coverage", result["noise_dbm"]["warnings"])
        self.assertIn("imbalance", result["noise_dbm"]["warnings"])
        self.assertTrue(result["loss_pct"]["usable"])

    def test_scan_counts_centres_missing_rssi_in_every_run(self):
        logs = [journal(n=40, clock=clock) for clock in (0, 10000)]
        for log in logs:
            for i, row in enumerate(log["events"]):
                row[5] = i // 2 % 4 if i < 24 else 4 + (i - 24) // 2
                if i >= 24:
                    row[6] = -128
        paths = [self.write(log, f"{i}.json") for i, log in enumerate(logs)]
        code, out, _ = self.cli("scan", *paths, "--strict")
        result = json.loads(out)
        noise = result["noise_dbm"]
        self.assertEqual(noise["observed"], 12)
        self.assertEqual(len(noise["rows"]), 4)
        self.assertEqual(noise["totals"], [24, 24])
        self.assertEqual(noise["matched"], [24, 24])
        self.assertEqual(noise["warnings"], ["coverage"])
        self.assertTrue(result["loss_pct"]["usable"])
        self.assertEqual(code, 1)

    @unittest.skipUnless(os.environ.get("DISPLAY") or os.name == "nt", "requires Tk display")
    def test_window_import_save_replay_scan(self):
        import customtkinter as ctk

        def widgets(parent):
            for widget in parent.winfo_children():
                yield widget
                yield from widgets(widget)

        root = ctk.CTk()
        self.addCleanup(root.destroy)
        win = radio_lab.open_lab(root)
        win.update_idletasks()
        buttons = {b.cget("text"): b for b in widgets(win) if isinstance(b, ctk.CTkButton)}
        report = next(w for w in widgets(win) if isinstance(w, ctk.CTkTextbox))
        path = str(self.write(journal()))
        case = str(self.root / "incident.json")
        with (patch("tkinter.filedialog.askopenfilename", side_effect=[path, case, path, path]),
              patch("tkinter.filedialog.asksaveasfilename", return_value=case)):
            buttons["Один журнал"].invoke()
            self.assertIn("24 из 24", report.get("1.0", "end"))
            buttons["Сохранить инцидент…"].invoke()
            buttons["Повторить…"].invoke()
            self.assertIn("Повтор совпал", report.get("1.0", "end"))
            buttons["Контроль A/A"].invoke()
            self.assertIn("перекрытие", report.get("1.0", "end"))
            self.assertEqual(buttons["Сохранить инцидент…"].cget("state"), "disabled")
