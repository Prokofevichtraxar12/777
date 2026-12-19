"""Build and run native RX/TX simulations without a PlatformIO installation."""
import subprocess
import tempfile
from pathlib import Path


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CASES = [
    ("7,2400,2432,2448,2480", None),
    ("7,2400,2432,2448,2480", "2410,2430,0"),
    ("17,2100,2600,750,1020", None),
    ("0,2410,2430,0,0", None),
    ("7,750,1020,0,0", None),
]

with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / "pair"
    for config, base in CASES:
        flags = [f"-DAUTO_TUNE={config}"]
        if base:
            flags.append(f"-DCUSTOM_FREQ={base}")
        subprocess.run([
            "g++", "-std=c++11", "-fsanitize=undefined", "-fno-sanitize-recover=all",
            "-DTARGET_NATIVE", "-DUNIT_TEST", "-DPROGMEM=", *flags,
            "-Iinclude", *(f"-I{d}" for d in (ROOT / "lib").iterdir() if d.is_dir()),
            HERE / "pair.cpp", "-o", exe,
        ], cwd=ROOT, check=True)
        subprocess.run([exe], check=True)
        print(f"PASS AUTO_TUNE={config} CUSTOM_FREQ={base}")
