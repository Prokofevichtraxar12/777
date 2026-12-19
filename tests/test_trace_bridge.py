"""Exercise the actual streaming response through the desktop import path."""

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CLI = ROOT / "app/radio_lab.py"

SOURCE = r"""
#define ICACHE_RAM_ATTR
#include "zarnitsa_trace.h"
#include <cstdlib>

int main(int argc, char **argv)
{
    using namespace Zarnitsa;
    const bool tx = argv[1][0] == 'T';
    const uint32_t period = periodUs(std::atoi(argv[2]));
    Trace log{};
    for (unsigned i = 0; i < 330; ++i)
    {
        const bool down = i % 8 == 0;
        const bool lost = !tx && i == 255;
        const auto kind = down ? telemetry : lost ? missed : rc;
        log.record((tx ? 100U : UINT32_MAX - 5000U) + i * period / 1000,
                   uint8_t(i), period, 8, kind, (i / 2) % 24,
                   tx || down ? -128 : -95, down || lost ? 71 : 1);
    }
    TraceStream response(log, argv[1]);
    uint8_t bytes[7];
    while (auto size = response(bytes, sizeof(bytes), 0))
        fwrite(bytes, 1, size, stdout);
}
"""


class TraceBridge(unittest.TestCase):
    def test_paired_export_rollover_and_replay(self):
        import sys
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            exe = folder / "trace"
            subprocess.run([os.environ.get("CXX", "g++"), "-std=c++11", "-x", "c++", "-",
                            "-I", ROOT / "firmware/include", "-o", exe],
                           input=SOURCE, text=True, check=True)
            paths = [folder / "RX.json", folder / "TX.json"]
            run = [sys.executable, "-B", CLI]
            for hz in (14, 3):
                with self.subTest(hz=hz):
                    case = folder / f"case-{hz}.json"
                    for p in paths:
                        data = subprocess.check_output([exe, p.stem, str(hz)])
                        self.assertEqual({row[2] for row in json.loads(data)["events"]}, {hz})
                        p.write_bytes(data)
                    report = json.loads(subprocess.check_output([*run, "blackbox", *paths, "--strict", "--save", case]))
                    self.assertEqual(report["alignment"]["overlap"], 256)
                    rx = report["reports"]["RX"]
                    self.assertEqual(rx["breaks"], [])
                    self.assertEqual(rx["loss_reasons"], {"reception": 1})
                    self.assertAlmostEqual(rx["max_interval_ms"], 3000 / hz, delta=1)
                    subprocess.run([*run, "replay", case], stdout=subprocess.DEVNULL, check=True)
