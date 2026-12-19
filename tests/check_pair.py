"""Check actual target layouts and optionally seal a generic build in a temporary directory."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
HW = ROOT / "firmware/hardware"
sys.path[:0] = [str(ROOT / "flasher"), str(ROOT / "firmware/python")]
import milflasher
import pair_check
from UnifiedConfiguration import findFirmwareEnd


def has_radio_panel(image):
    for match in re.finditer(b"\x1f\x8b\x08", image):
        try:
            asset = zlib.decompress(image[match.start():], 31)
        except zlib.error:
            continue
        if all(text in asset for text in (b"radio-options-panel", b"zn-radio", b"Save radio", b"Reset radio only")):
            return True
    return False


def profile_callsign(text):
    """Resolve the desktop override without treating any name in the BIN as correct."""
    name = None
    for line in text.splitlines():
        if line.strip() == "!-DDEVICE_NAME":
            name = None
        elif match := re.fullmatch(r'-DDEVICE_NAME="([A-Za-z0-9_-]{1,16})"', line.strip()):
            name = match[1]
    return None if name == "Unified" else name  # bare PlatformIO placeholder


def check(board, image, private=False, grid=96, callsign=None):
    targets = json.loads((HW / "targets.json").read_text(encoding="utf-8"))
    for part in board["target"].split("."):
        targets = targets[part]
    end = findFirmwareEnd(io.BytesIO(image))
    assert targets["firmware"] == board["pio_env"].split("_via_")[0]
    assert b"\xbe\xef\xca\xfe" + targets["firmware"].upper().encode() + b"\0" in image[:end]
    link = pair_check.profile(board, image)
    assert link[1] == grid, "Unexpected grid"
    assert has_radio_panel(image[:end]), "Missing Wi-Fi panel in the embedded SX128X web bundle"
    assert (b"Radio settings require disarmed WiFi" in image[:end]) == bool(link[3] and not link[10])
    for i, (sensitivity, toa) in enumerate(((-121, 36960), (-124, 68781), (-127, 127336), (-118, 20410),
                                            (-129, 254672))):
        assert struct.pack("<BxhI", i, sensitivity, toa) in image[:end], "Incorrect airtime"
    assert image[end:end + 128].rstrip(b"\0").decode() == targets["product_name"] == board["description"]
    assert image[end + 128:end + 144].rstrip(b"\0").decode() == (callsign or targets["lua_name"])
    options = json.loads(image[end + 144:end + 656].rstrip(b"\0"))
    assert not options.keys() & {"wifi-password", "wifi-ssid", "zarnitsa-mask"}
    assert ("uid" in options) == private and bool(options.get("uid-obf")) == private
    role = "TX" if board["platform"] == "esp32" else "RX"
    assert b"Zarnitsa 1" in image[:end]
    assert ("Zarnitsa " + role).encode() in image[:end]
    assert b"/zn-trace\0" in image[:end], "Missing Wi-Fi trace export"
    if role == "TX":
        assert (b"Wide;Snapshot\0" if link[0] == pair_check.SNAPSHOT_REVISION else b"Wide;Hybrid\0") in image[:end]
        assert b"7Hz;14Hz;24Hz;44Hz;3Hz\0" in image[:end]
        assert b"Std;;;;;1:16;1:8;1:4;1:2\0" in image[:end]
        if private:
            for status in (b"Restore Pair", b"TX crypto", b"Wait session"):
                assert status in image[:end], f"Missing personalised TX field: {status!r}"
        for status in (b"Rate: wait RX", b"Rate unchanged", b"Check RC input", b"TLM: wait RX", b"Bind rate"):
            assert status in image[:end], f"Missing packet-rate status: {status!r}"
    else:
        assert b"RC age (ms)" in image[:end]
    layout = json.loads((HW / role / targets["layout_file"]).read_text(encoding="utf-8"))
    layout.update(targets.get("overlay", {}))
    if role == "TX":
        for pin in ("radio_nss_2", "radio_busy_2", "radio_dio1_2", "power_txen_2", "power_rxen_2"):
            assert layout.get(pin, -1) == -1, f"Single-radio build cannot use {pin}"
    assert json.loads(image[end + 656:end + 2704].rstrip(b"\0")) == layout
    if "logo_file" in targets:
        logo = (HW / "logo" / targets["logo_file"]).read_bytes()
        assert image[end + 2704:].startswith(logo)
    if "prior_target_name" in targets:
        assert image.endswith(b"\xbe\xef\xca\xfe" + targets["prior_target_name"].upper().encode() + b"\0")
    print(f"{board['description']}: {len(image)} bytes, SF9–12, Bind {options['zn-link'][9]} Hz, layout and options OK")
    return options


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path(milflasher.OUT_DIR))
    parser.add_argument("--seal", action="store_true", help="test .pio images from build --generic")
    parser.add_argument("--grid", type=int, choices=pair_check.GRIDS, default=96, help="expected channel count")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O to enable assertions")
    test_uid = os.urandom(6)
    keys = {}
    with tempfile.TemporaryDirectory() as tmp:
        check_builds(args, Path(tmp), test_uid, keys)


def check_builds(args, tmp, test_uid, keys):
    profiles = {}
    config = ROOT / "firmware/super_defines.txt"
    text = config.read_text(encoding="utf-8") if config.is_file() else ""
    callsign = profile_callsign(text)
    for preset, board in milflasher.PRESETS.items():
        if not args.seal:
            image = (args.out / (preset + ".bin")).read_bytes()
            profiles[preset] = check(board, image, grid=args.grid, callsign=callsign)["zn-link"]
            continue
        import private_firmware
        folder = Path(milflasher.build_dir(preset))
        path = tmp / (preset + ".znfw")
        key = keys[preset] = os.urandom(32)
        source = (folder / "firmware.bin").read_bytes()
        offset = findFirmwareEnd(io.BytesIO(source)) + 144
        generic = json.loads(source[offset:offset + 512].rstrip(b"\0"))
        private_firmware.seal(path, board, folder, key, test_uid)
        opts = check(board, private_firmware.unseal(path, board, key)["firmware.bin"],
                     private=True, grid=args.grid, callsign=callsign)
        assert opts["uid"] == [u ^ m for u, m in zip(test_uid, generic["zarnitsa-mask"])]
        assert (folder / "firmware.bin").read_bytes() == source
        profiles[preset] = opts["zn-link"]
    assert all(value == profiles["tx12"] for value in profiles.values())
    if args.seal:
        digest = (hashlib.sha256(text.encode()).hexdigest()
                  if "-DZARNITSA_VAULT_BINDING" in text.splitlines() else None)
        for tx in ("tx12", "micro1w"):
            for rx in ("sb_nano", "bf_nano"):
                pair_check.verify_pair(tx, rx, milflasher.PRESETS, tmp, keys[tx] + keys[rx],
                                       (profiles[tx][2:-1], digest))
                print(f"{tx} + {rx}: paired image check OK")


if __name__ == "__main__":
    main()
