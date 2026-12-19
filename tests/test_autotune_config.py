import contextlib
import io
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "app"))
sys.path.insert(0, str(ROOT / "firmware/python"))
import config_gen
from diagnostics import build_expectation, radio_settings
from zn_link import PLAIN_REVISION, SNAPSHOT_REVISION


class BuildEnv(dict):
    def Append(self, **kwargs):
        self.update(kwargs)

    def GetOption(self, name):
        return False


def build_flags(profile, extra="", *, metadata=False, native=False, rx=False, options=False):
    """Run the real PlatformIO flag parser against the shipped defaults."""
    env = BuildEnv(PIOENV="Unified_ESP32_2400_TX_via_UART", BUILD_FLAGS=["-DZARNITSA_RATES"])
    if native:
        env.update(PIOENV="native", BUILD_FLAGS=[])
    elif rx:
        env.update(PIOENV="Unified_ESP8285_2400_RX_via_UART")
    with tempfile.TemporaryDirectory() as directory, contextlib.chdir(directory):
        os.symlink(ROOT / "firmware/user_defines.txt", "user_defines.txt")
        overrides = config_gen.render(profile) if profile is not None else ""
        Path("super_defines.txt").write_text(overrides + extra, encoding="utf-8", newline="\n")
        with contextlib.redirect_stdout(io.StringIO()), patch("elrs_helpers.get_git_version",
                return_value={"sha": "000000", "version": "test"}):
            runpy.run_path(str(ROOT / "firmware/python/build_flags.py"),
                           init_globals={"Import": lambda name: None, "env": env})
    if options:
        return env["OPTIONS_JSON"]
    return env["OPTIONS_JSON"]["zn-link"] if metadata else env["BUILD_FLAGS"]


class ConfigTest(unittest.TestCase):
    profile = dict(binding_phrase="test", autotune_enabled=True, autotune_channel=17,
                   band1_min=2400, band1_max=2442, band2_min=2457, band2_max=2480)

    def test_desktop_overrides_and_native_isolation(self):
        flags = build_flags(None, '-DDISCONNECT_TIMEOUT_SEC=30\n-DDISCONNECT_TIMEOUT_SEC=6\n'
                                  '-DRELAY="0,0,0,8,31,0"\n!-DRELAY\n'
                                  '-DTX_POWER="12,100,250"\n!-DTX_POWER')
        self.assertEqual([f for f in flags if f.startswith("-DDISCONNECT_")], ["-DDISCONNECT_TIMEOUT_SEC=6"])
        self.assertFalse(any(f.startswith(("=", "-DRELAY", "-DTX_POWER")) for f in flags))
        self.assertIn("-DLATEST_VERSION=" + ",".join(map(str, b"Zarnitsa 1")), flags)
        self.assertEqual(build_flags(dict(self.profile, dual_enabled=True), native=True),
                         build_flags(None, native=True))

    def test_optional_controls_are_role_specific(self):
        extra = '-DRELAY="0,0,0,8,31,0"\n-DTX_POWER="12,100,250"'
        for rx in (True, False):
            flags = build_flags(None, extra, rx=rx)
            self.assertEqual(any(f.startswith("-DRELAY=") for f in flags), rx)
            self.assertEqual(any(f.startswith("-DTX_POWER=") for f in flags), not rx)
        with self.assertRaisesRegex(ValueError, "FAILSAFE"):
            build_flags(None, '-DFAILSAFE="12,1000,1,1000"', rx=True)

    def test_generic_sealing_never_omits_session_support(self):
        with patch.dict("os.environ", ZARNITSA_GENERIC_BUILD="1"):
            for rx in (True, False):
                for profile in (None, self.profile):
                    flags = build_flags(profile, rx=rx)
                    for feature in ("ZARNITSA_SESSION_LINK", "ZARNITSA_AIR_CRYPTO"):
                        self.assertEqual(flags.count("-D" + feature), 1)

    def test_pair_metadata_matches_effective_profile(self):
        for profile, extra, grid in (
            (None, "", 96),
            (self.profile, "", 100),
            (dict(self.profile, autotune_enabled=False), "", 96),
            (dict(self.profile, autotune_channel=32, custom_min=2300, custom_max=2410), "", 96),
            (dict(self.profile, autotune_channel=7), "-DRegulatory_Domain_EU_CE_2400", 80),
        ):
            with self.subTest(profile=profile, grid=grid):
                self.assertEqual(build_flags(profile, extra, metadata=True),
                                 [PLAIN_REVISION, grid, *radio_settings(profile or {}), "000000"])

    def test_firmware_and_build_revisions_match(self):
        self.assertNotEqual(PLAIN_REVISION, SNAPSHOT_REVISION)
        for snapshot in (False, True):
            revision = build_flags(dict(self.profile, snapshot=snapshot), metadata=True)[0]
            source = ('#include "zarnitsa_link.h"\n'
                      f'static_assert(Zarnitsa::wireRevision == {revision}, "zn-link mismatch");\n')
            flags = ["-DZN_SNAPSHOT"] if snapshot else []
            subprocess.run([os.environ.get("CXX", "g++"), "-std=c++11", "-fsyntax-only",
                            "-I", ROOT / "firmware/include", *flags, "-x", "c++", "-"],
                           input=source, text=True, check=True)

    def test_generic_build_tracks_the_public_profile_for_both_roles(self):
        cfg = dict(self.profile, relay_enabled=True, txpower_enabled=True, txpower_p1=10, txpower_p2=-25)
        expected = build_expectation(cfg)
        self.assertEqual(expected, build_expectation(dict(cfg, binding_label="new", binding_phrase="different")))
        with patch.dict(os.environ, ZARNITSA_GENERIC_BUILD="1"):
            for rx in (False, True):
                opts = build_flags(cfg, rx=rx, options=True)
                self.assertEqual(opts["zn-config"], expected[-32:].hex())
                self.assertNotIn("zn-config", build_flags(None, rx=rx, options=True))
                windows = config_gen.render(cfg).replace("\n", "\r\n")
                self.assertEqual(opts["zn-config"], build_flags(None, windows, rx=rx, options=True)["zn-config"])
                self.assertNotEqual(opts["zn-config"], build_flags(cfg, "-DTX_POWER=\"8,10,25\"",
                                                                   rx=rx, options=True)["zn-config"])

    def test_image_check_uses_the_effective_desktop_name(self):
        from check_pair import profile_callsign
        custom = config_gen.render(dict(self.profile, callsign="One_Two-12345678"))
        self.assertEqual(profile_callsign(custom), "One_Two-12345678")
        self.assertIsNone(profile_callsign(custom + config_gen.render(self.profile)))
        self.assertIsNone(profile_callsign("#-DDEVICE_NAME=\"comment\""))

    def test_pair_binding_rate_independent_of_autotune(self):
        for hz in (7, 14, 24, 44, 50):
            profile = dict(self.profile, binding_rate=hz, autotune_enabled=False)
            self.assertFalse(config_gen.validate(profile))
            self.assertIn(f"-DBINDING_RATE={hz}", build_flags(profile))
            self.assertEqual(build_flags(profile, metadata=True)[2:-1], [0] * 7 + [hz] + [0] * 4)
        for hz in (0, 3, 25, 82, 145):
            self.assertTrue(config_gen.validate(dict(self.profile, binding_rate=hz)))
            with self.assertRaises(ValueError):
                build_flags(self.profile, f"-DBINDING_RATE={hz}")

    def test_guard_reserved_switches_and_disable_legacy_failsafe(self):
        for channel in (1, 5, 13, 16):
            self.assertTrue(config_gen.validate(dict(self.profile, autotune_channel=channel)))
        legacy = dict(self.profile, failsafe_enabled=True, failsafe_channel=7)
        self.assertTrue(any("FAILSAFE" in e for e in config_gen.validate(legacy)))
        self.assertNotIn(7, config_gen.switch_assignments(legacy))
        for cfg in (self.profile, legacy):
            self.assertIn("!-DFAILSAFE", config_gen.render(cfg).splitlines())
            self.assertFalse(any(flag.startswith("-DFAILSAFE") for flag in build_flags(cfg)))

    def test_full_pool_always_auto_by_default(self):
        expected = ",".join(map(str, b"17,2100,2700,0,0"))
        for profile in (None, dict(binding_phrase="test", lock_rate_armed=False)):
            flags = build_flags(profile)
            self.assertNotIn("-DZARNITSA_ZN2500", flags)
            self.assertEqual([f for f in flags if "AUTO_TUNE" in f], ["-DAUTO_TUNE=" + expected])
            self.assertIn("-DLOCK_RATE_WHEN_ARMED", flags)

    def test_narrow_grid(self):
        upper = dict(self.profile, band1_min=2480, band1_max=2500, band2_min=0, band2_max=0,
                     custom_min=2480, custom_max=2500)
        self.assertFalse(config_gen.validate(upper))
        self.assertIn("-DZARNITSA_ZN2500", build_flags(upper))
        self.assertIn("-DCUSTOM_FREQ=2480,2500,0", build_flags(upper))
        with self.assertRaises(ValueError):
            build_flags(upper, "-DRegulatory_Domain_EU_CE_2400")
        for low, high in ((2400, 2408), (2500, 2500), (2480, 2701)):
            invalid = dict(upper, band1_min=low, band1_max=high)
            self.assertTrue(config_gen.validate(invalid))
            with self.assertRaises(ValueError):
                build_flags(invalid)

    def test_wide_grid_and_actual_centres(self):
        wide = dict(self.profile, band1_min=2100, band1_max=2350, band2_min=2450, band2_max=2700,
                    custom_min=2300, custom_max=2410)
        self.assertFalse(config_gen.validate(wide))
        self.assertNotIn("-DZARNITSA_ZN2500", build_flags(wide))
        self.assertIn("-DCUSTOM_FREQ=2300,2410,0", build_flags(wide))
        for changes in (dict(band1_max=2103), dict(band2_min=2697),
                        dict(band1_min=2099), dict(band2_max=2701), dict(custom_min=2390)):
            invalid = dict(wide, **changes)
            self.assertTrue(config_gen.validate(invalid))
            with self.assertRaises(ValueError):
                build_flags(invalid)
        for changes in (dict(band1_max=2104), dict(band2_min=2696)):
            valid = dict(wide, **changes)
            self.assertFalse(config_gen.validate(valid))
            build_flags(valid)
        build_flags(None, "-DRegulatory_Domain_EU_CE_2400")

    def test_replaces_default(self):
        self.assertFalse(config_gen.validate(self.profile))
        flags = build_flags(self.profile)
        expected = ",".join(map(str, b"17,2400,2442,2457,2480"))
        self.assertEqual([f for f in flags if "AUTO_TUNE" in f], ["-DAUTO_TUNE=" + expected])

    def test_disables_default(self):
        flags = build_flags(dict(self.profile, autotune_enabled=False))
        self.assertFalse(any("AUTO_TUNE" in f or f.startswith("=") for f in flags))

    def test_custom_range(self):
        profile = dict(self.profile, custom_min=2410, custom_max=2430)
        self.assertFalse(config_gen.validate(profile))
        self.assertIn("-DCUSTOM_FREQ=2410,2430,0", build_flags(profile))
        for cfg in (self.profile, dict(profile, autotune_enabled=False)):
            self.assertFalse(any("CUSTOM_FREQ" in flag for flag in build_flags(cfg)))
        for low, high in ((0, 2410), (2410, 2411), (2450, 2430), (2410, 2701)):
            self.assertTrue(config_gen.validate(dict(profile, custom_min=low, custom_max=high)))

    def test_invalid_pools(self):
        for changes in (dict(band1_min=2099), dict(band2_max=2701),
                        dict(band2_min=0), dict(band1_max=2401, band2_min=0, band2_max=0),
                        dict(autotune_channel=33)):
            with self.subTest(changes=changes):
                self.assertTrue(config_gen.validate(dict(self.profile, **changes)))

    def test_manual_flags(self):
        for flag in ('-DCUSTOM_FREQ2="2450,2480,0,70"', '-DCUSTOM_FREQ="800,850,0"',
                     '-DAUTO_TUNE="7,2099,2600,0,0"', '-DAUTO_TUNE="7,2400,2401,0,0"',
                     '-DAUTO_TUNE="7,2400,2440,750,1020"'):
            with self.subTest(flag=flag), self.assertRaises(ValueError):
                build_flags(self.profile, flag)
        self.assertEqual(build_flags(self.profile, '-DAUTO_TUNE="263,2400,2442,2457,2480"'),
                         build_flags(self.profile))

    def test_snapshot_pair(self):
        cfg = dict(self.profile, snapshot=True)
        for rx in False, True:
            self.assertIn("-DZN_SNAPSHOT", build_flags(cfg, rx=rx))
            self.assertEqual(build_flags(cfg, metadata=True, rx=rx),
                             [SNAPSHOT_REVISION, 100, *radio_settings(cfg), "000000"])
        self.assertEqual(radio_settings(cfg)[-1], 128)
        for override in (dict(fast_mask=1), dict(autotune_channel=9), dict(snapshot="yes"),
                         dict(relay_enabled=True, relay_led_channel=9, relay_led_pos=31)):
            self.assertTrue(config_gen.validate(dict(cfg, **override)))
        for flag in ("-DZN_SNAPSHOT=0", "-DZN_FAST_MASK=1"):
            with self.assertRaises(ValueError):
                build_flags(cfg, flag)

    def test_switch_profiles_and_priority(self):
        cfg = dict(self.profile, dual_enabled=True, autotune_channel=7, fast_mask=66)
        for ch, mode in ((7, 70), (17, 0), (12, 120)):
            profile = dict(cfg, autotune_channel=ch)
            self.assertFalse(config_gen.validate(profile))
            self.assertIn(f"-DCUSTOM_FREQ2=2457,2480,0,{mode}", build_flags(profile))
            self.assertEqual(build_flags(profile, metadata=True),
                             [PLAIN_REVISION, 100, *radio_settings(profile), "000000"])
        self.assertEqual(config_gen.switch_assignments(cfg), {7: ["CUSTOM_FREQ2"]})
        for changes in (dict(band2_min=2440), dict(band2_min=2479), dict(autotune_enabled=False),
                        dict(autotune_channel=0), dict(custom_min=2410, custom_max=2430),
                        dict(relay_enabled=True, relay_led_channel=7), dict(fast_mask=31), dict(fast_mask=128)):
            self.assertTrue(config_gen.validate(dict(cfg, **changes)))
        for bad in ("72", "71", "1", "2", "50", "130"):
            with self.assertRaises(ValueError):
                build_flags(cfg, f'-DCUSTOM_FREQ2="2457,2480,0,{bad}"')
        for bad in ("31", "128", "-1", "1,2"):
            with self.assertRaises(ValueError):
                build_flags(cfg, "-DZN_FAST_MASK=" + bad)
        manual = '-DCUSTOM_FREQ="2400,2430,0"\n-DCUSTOM_FREQ2="2455,2480,0,70"'
        self.assertEqual(build_flags(None, manual, metadata=True)[1:-1],
                         [100, 17, 2400, 2430, 2455, 2480, 2400, 2430, 50, 2455, 2480, 70, 0])


if __name__ == "__main__":
    unittest.main()
