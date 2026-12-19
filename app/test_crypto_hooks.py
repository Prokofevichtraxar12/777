"""Source-level regression guard for the air-crypto counter hooks.

The native suite drives both crypto sides with explicit calls, so it cannot
notice a missing AirCrypto_NonceSync at a real OtaNonce mutation site in
tx_main.cpp/rx_main.cpp (a missing hook once froze the RX slot counter at
zero, which would have failed every encrypted packet on the bench only).
These tests pin the integration invariants the crypto layer relies on.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "firmware" / "src"
WINDOW = 9

MUTATION = re.compile(r"\bOtaNonce\s*(\+\+|=(?!=))")
EXEMPTIONS = (
    # SYNC-packet correction: TentativeConnection drops the link state,
    # which stops crypto via setConnectionState -> SessionLink_OnLinkDown
    "TentativeConnection",
    # EnterBindingMode: binding runs on the rendezvous layer, crypto is off
    "InBindingMode = true",
)


def mutation_sites(path):
    lines = path.read_text(encoding="utf-8").splitlines()
    for idx, line in enumerate(lines):
        if MUTATION.search(line):
            window = lines[idx : idx + WINDOW]
            yield idx + 1, line.strip(), window


class CryptoHookTest(unittest.TestCase):
    def test_every_nonce_mutation_tracks_crypto(self):
        for name in ("tx_main.cpp", "rx_main.cpp"):
            path = SRC / name
            sites = list(mutation_sites(path))
            self.assertGreater(len(sites), 0, f"{name}: no OtaNonce sites found, guard is blind")
            for lineno, line, window in sites:
                synced = any("AirCrypto_NonceSync" in w for w in window)
                exempt = any(any(ex in w for ex in EXEMPTIONS) for w in window)
                self.assertTrue(
                    synced or exempt,
                    f"{name}:{lineno} `{line}` mutates OtaNonce without "
                    "AirCrypto_NonceSync or a link-down exemption",
                )

    def test_sync_correction_drops_the_link(self):
        # The crypto counter survives only because a nonce correction from a
        # SYNC packet always goes through TentativeConnection, which stops
        # the session (and crypto) before any backwards delta can apply
        path = SRC / "rx_main.cpp"
        sites = [
            (lineno, window)
            for lineno, line, window in mutation_sites(path)
            if "otaSync->nonce" in line
        ]
        self.assertEqual(1, len(sites), "expected exactly one SYNC correction site")
        lineno, window = sites[0]
        self.assertTrue(
            any("TentativeConnection" in w for w in window),
            f"rx_main.cpp:{lineno} SYNC correction no longer drops the link",
        )

    def test_link_state_machine_stops_crypto(self):
        common = (ROOT / "firmware" / "include" / "common.h").read_text(encoding="utf-8")
        body = common[common.index("setConnectionState") :]
        self.assertIn("SessionLink_OnLinkDown", body)
        self.assertIn("SessionLink_TxArmRequest", body)


if __name__ == "__main__":
    unittest.main()
