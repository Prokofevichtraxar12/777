"""Run the PlatformIO pre-script without a shared generated include."""

import contextlib
from pathlib import Path
import runpy
import tempfile
import unittest


FIRMWARE = Path(__file__).resolve().parents[1] / "firmware"


class Env(dict):
    def StringifyMacro(self, value):
        return f'\\"{value}\\"'

    def Append(self, **kwargs):
        self.update(kwargs)


class WebBundleTest(unittest.TestCase):
    def test_each_target_uses_its_own_existing_header(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.chdir(tmp):
            for chip in ("sx128x", "sx127x", "lr1121"):
                for role in ("tx", "rx"):
                    for cpu in (("ESP32",) if chip == "lr1121" else ("ESP32", "ESP8285")):
                        env = Env(PIOENV=f"Unified_{cpu}_2400_{role.upper()}_via_UART",
                                  BUILD_FLAGS=[f"-DRADIO_{chip.upper()}=1"])
                        runpy.run_path(str(FIRMWARE / "python/copy_html.py"),
                                       init_globals={"Import": lambda _: None, "env": env})
                        suffix = "-8285" if cpu == "ESP8285" else ""
                        name = f"web-{chip}-{role}{suffix}.h"
                        self.assertEqual(env["CPPDEFINES"], [("ELRS_WEB_HEADER", env.StringifyMacro(name))])
                        self.assertEqual(env["CPPPATH"], ["$PROJECT_DIR/html/headers"])
                        self.assertTrue((FIRMWARE / "html/headers" / name).is_file())
                        self.assertEqual(Path.cwd(), Path(tmp).resolve())
                        self.assertEqual(list(Path(tmp).iterdir()), [])
