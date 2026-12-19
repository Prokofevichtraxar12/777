"""Check actual target layouts and optionally seal a generic build in a temporary directory."""
import argparse
import io
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HW = ROOT / "firmware/hardware"
sys.path[:0] = [str(ROOT / "flasher"), str(ROOT / "firmware/python")]
import milflasher
from UnifiedConfiguration import findFirmwareEnd


def check(board, image, private=False):
    targets = json.loads((HW / "targets.json").read_text(encoding="utf-8"))
    for part in board["target"].split("."):
        targets = targets[part]
    end = findFirmwareEnd(io.BytesIO(image))
    assert targets["firmware"] == board["pio_env"].split("_via_")[0]
    assert b"\xbe\xef\xca\xfe" + targets["firmware"].upper().encode() + b"\0" in image[:end]
    # Check the compiled fhss_config_t, not just the text of the build flags.
    # SX1280 tuning words use a 52 MHz crystal and an 18-bit divisor.
    grid = struct.pack("<4I", 2103125000 * (1 << 18) // 52000000,
                       2696875000 * (1 << 18) // 52000000, 96, 2400000000)
    assert grid in image[:end], "Expected the 96-channel ZN2700 firmware profile"
    # Xtensa layouts of expresslrs_mod_settings_s and expresslrs_rf_pref_params_s.
    # Verify the actual selectable tables on both ends, including 32-bit TOA.
    def modulation(index, rate, sf, preamble, period):
        return struct.pack("<9B3xI2B2x", index, 1, rate, 0x18, sf << 4, 7,
                           preamble, 7, 2, period, 8, 1)

    modes = [(10, 10, 41667, 36960), (11, 8, 71429, 68781), (12, 8, 142857, 127336)]
    table = b"".join(modulation(i, 40 + i, sf, preamble, period)
                     for i, (sf, preamble, period, _) in enumerate(modes))
    assert table in image[:end], "Expected SF10/11/12 at 24/14/7 Hz"
    assert modulation(0, 21, 8, 12, 20000) in image[:end], "Expected separate SF8 binding profile"
    for i, (_, _, _, toa) in enumerate(modes):
        assert struct.pack("<BxhI", i, -121 - 3 * i, toa) in image[:end], "Incorrect airtime"
    assert image[end:end + 128].rstrip(b"\0").decode() == targets["product_name"] == board["description"]
    assert image[end + 128:end + 144].rstrip(b"\0").decode() == targets["lua_name"]
    options = json.loads(image[end + 144:end + 656].rstrip(b"\0"))
    assert not options.keys() & {"wifi-password", "wifi-ssid", "zarnitsa-mask"}
    assert ("uid" in options) == private and bool(options.get("uid-obf")) == private
    role = "TX" if board["platform"] == "esp32" else "RX"
    if role == "TX":
        assert b"7Hz;14Hz;24Hz\0" in image[:end]
        for status in (b"Rate: wait RX", b"Rate unchanged", b"Check RC input"):
            assert status in image[:end], f"Missing packet-rate status: {status!r}"
    layout = json.loads((HW / role / targets["layout_file"]).read_text(encoding="utf-8"))
    layout.update(targets.get("overlay", {}))
    assert json.loads(image[end + 656:end + 2704].rstrip(b"\0")) == layout
    if "logo_file" in targets:
        logo = (HW / "logo" / targets["logo_file"]).read_bytes()
        assert image[end + 2704:].startswith(logo)
    if "prior_target_name" in targets:
        assert image.endswith(b"\xbe\xef\xca\xfe" + targets["prior_target_name"].upper().encode() + b"\0")
    print(f"{board['description']}: {len(image)} bytes, SF10/11/12, bind, layout and options OK")
    return options


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path(milflasher.OUT_DIR))
    parser.add_argument("--seal", action="store_true", help="test .pio images from build --generic")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O to enable assertions")
    test_uid = os.urandom(6)
    for preset, board in milflasher.PRESETS.items():
        if not args.seal:
            check(board, (args.out / (preset + ".bin")).read_bytes())
            continue
        import private_firmware
        folder = Path(milflasher.build_dir(preset))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / (preset + ".znfw")
            key = os.urandom(32)
            source = (folder / "firmware.bin").read_bytes()
            offset = findFirmwareEnd(io.BytesIO(source)) + 144
            generic = json.loads(source[offset:offset + 512].rstrip(b"\0"))
            private_firmware.seal(path, board, folder, key, test_uid)
            opts = check(board, private_firmware.unseal(path, board, key)["firmware.bin"], private=True)
            assert opts["uid"] == [u ^ m for u, m in zip(test_uid, generic["zarnitsa-mask"])]
            assert (folder / "firmware.bin").read_bytes() == source


if __name__ == "__main__":
    main()
