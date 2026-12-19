"""Inspect only local images. Never print options or write the decrypted BIN."""

import io
import json
import struct

from UnifiedConfiguration import findFirmwareEnd
from zn_link import PLAIN_REVISION, SNAPSHOT_REVISION


GRIDS = {
    96: (2103125000, 2696875000, 2400000000),
    100: (2400400000, 2499400000, 2450000000),
    80: (2400400000, 2479400000, 2440000000),
}

# Internal desktop IPC. These public inputs are independent of the vault.
EXPECTATION = struct.Struct("<12H32s")


def unpack_expectation(data):
    *settings, digest = EXPECTATION.unpack(data)
    return settings, digest.hex()


def modulation(index, rate, sf, preamble, period, bw=0x18, tlm=7):
    # Xtensa expresslrs_mod_settings_s: LI 4/8, hop every two slots.
    # Defaults: BW800, replies 1:4. The 3 Hz profile is BW406 with 1:8 replies.
    return struct.pack("<9B3xI2B2x", index, 1, rate, bw, sf << 4, 7,
                       preamble, tlm, 2, period, 8, 1)


RATES = {
    24: modulation(0, 40, 10, 10, 41667),
    14: modulation(1, 41, 11, 8, 71429),
    7: modulation(2, 42, 12, 8, 142857),
    44: modulation(3, 43, 9, 12, 22727),
    3: modulation(4, 44, 12, 8, 333333, bw=0x26, tlm=6),
}
RATE_TABLE = b"".join(RATES.values())
# The fifth working waveform is not a supported Bind choice.
BIND = {50: modulation(0, 21, 8, 12, 20000), **{hz: RATES[hz] for hz in (44, 24, 14, 7)}}


def grid_table(count):
    first, last, center = GRIDS[count]
    return struct.pack("<4I", first * (1 << 18) // 52000000,
                       last * (1 << 18) // 52000000, count, center)


def profile(board, image, expected=None):
    end = findFirmwareEnd(io.BytesIO(image))
    product = image[end:end + 128].rstrip(b"\0")
    options = json.loads(image[end + 144:end + 656].rstrip(b"\0"))
    if not isinstance(options, dict):
        raise ValueError("Invalid firmware options")
    link = options.get("zn-link")
    if (product != board["description"].encode() or options.get("is-airport")
            or not isinstance(link, list) or len(link) != 15
            or not all(type(n) is int for n in link[:-1])
            or link[1] not in GRIDS or link[9] not in BIND
            or not ((link[0] == PLAIN_REVISION and 0 <= link[13] <= 127 and link[13].bit_count() <= 4)
                    or (link[0] == SNAPSHOT_REVISION and link[13] == 128 and link[2] != 9 and link[12] != 90))
            or not isinstance(link[-1], str) or not link[-1]):
        raise ValueError("Unknown board or radio profile")
    if expected is not None:
        settings, digest = expected
        if link[2:-1] != settings or options.get("zn-config") != digest:
            raise ValueError("Image does not match the saved desktop profile")
    if any(link[10:13]) and (link[2] != 17 or link[3:5] != link[7:9] or link[5:7] != link[10:12]
                             or link[12] not in (0, 60, 70, 80, 90, 100, 110, 120)):
        raise ValueError("Invalid SWITCH profile")
    rates = image.find(RATE_TABLE, 0, end)
    if rates < 0 or image.find(grid_table(link[1]), 0, end) < 0:
        raise ValueError("Unexpected compiled radio tables")
    # A non-default bind record also occurs inside the normal modulation
    # table. Only the separate ZarnitsaBindMod is evidence of the bind rate.
    bind = BIND[link[9]]
    if image.find(bind, 0, rates) < 0 and image.find(bind, rates + len(RATE_TABLE), end) < 0:
        raise ValueError("Unexpected compiled bind rate")
    return link


def verify_pair(tx, rx, presets, directory, keys, expected):
    from private_firmware import unseal

    if len(keys) != 64 or presets[tx]["platform"] != "esp32" or presets[rx]["platform"] != "esp8266":
        raise ValueError("Expected a transmitter and a receiver")
    profiles = []
    for name, key in ((tx, keys[:32]), (rx, keys[32:])):
        files = unseal(directory / (name + ".znfw"), presets[name], key)
        profiles.append(profile(presets[name], files["firmware.bin"], expected))
    # Same vault record is enforced by each board-specific authenticated
    # container. Do not compare masked IDs: the mask differs on every build.
    if profiles[0] != profiles[1]:
        raise ValueError("Radio profiles differ")
