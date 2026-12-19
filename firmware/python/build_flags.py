Import("env")
import os
from random import randint
import sys
import hashlib
import fnmatch
import time
import re
import elrs_helpers
from zn_link import PLAIN_REVISION, SNAPSHOT_REVISION

build_flags = env.get('BUILD_FLAGS', [])
radio_ranges = {}
auto_channel = 0
switch_code = fast_mask = 0
json_flags = {}
define = ""
target_name = env.get('PIOENV', '').upper()

isRX = True if '_RX_' in target_name else False
generic = os.environ.get("ZARNITSA_GENERIC_BUILD") == "1"
os.environ.pop("ZARNITSA_BINDING_ID", None)
env.get("ENV", {}).pop("ZARNITSA_BINDING_ID", None)

def check_generic_flag(flag):
    if generic and re.search(r"-D\s*(?:MY_BINDING_PHRASE|MY_UID|UID_OBF_SALT|HOME_WIFI_\w+)\b", flag):
        raise ValueError("Remove manual binding and WiFi credentials before building in Zarnitsa")

def print_error(error):
    time.sleep(1)
    sys.stdout.write("\n\n\033[47;31m%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%\n")
    sys.stdout.write("\033[47;31m!!!              Zarnitsa build warning              !!!\n")
    sys.stdout.write("\033[47;31m%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%\n")
    sys.stdout.write("\033[47;30m  %s \n" % error)
    sys.stdout.write("\033[47;31m%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%\n\n\n")
    sys.stdout.flush()
    time.sleep(3)
    raise Exception('!!! %s !!!' % error)


def dequote(str):
    if str[0] == '"' and str[-1] == '"':
        return str[1:-1]
    return str

def uid_keystream(salt):
    # Must match deobfuscateUid() in lib/OPTIONS/options.cpp exactly
    seed = salt[0] | (salt[1] << 8) | (salt[2] << 16) | (salt[3] << 24)
    if seed == 0:
        seed = 0x9E3779B9
    stream = []
    for i in range(6):
        seed ^= (seed << 13) & 0xFFFFFFFF
        seed ^= seed >> 17
        seed ^= (seed << 5) & 0xFFFFFFFF
        stream.append((seed ^ salt[4 + (i % 2)]) & 0xFF)
    return stream

def new_uid_mask():
    # This public mask is not an encryption key.
    global build_flags
    salt = [b for b in os.urandom(6)]
    build_flags = [f for f in build_flags if not f.startswith("-DUID_OBF_SALT=")]
    build_flags.append("-DUID_OBF_SALT=" + ",".join(str(b) for b in salt))
    return uid_keystream(salt)

def obfuscate_uid(uid):
    json_flags['uid-obf'] = True
    return [u ^ k for u, k in zip(uid, new_uid_mask())]

def process_json_flag(define):
    parts = re.search(r"-D(.*)\s*=\s*(.*)$", define)
    if parts and define.startswith("-D"):
        if parts.group(1) == "MY_BINDING_PHRASE":
            json_flags['uid'] = obfuscate_uid([x for x in hashlib.md5(define.encode()).digest()[0:6]])
        if parts.group(1) == "HOME_WIFI_SSID":
            json_flags['wifi-ssid'] = dequote(parts.group(2))
        if parts.group(1) == "HOME_WIFI_PASSWORD":
            json_flags['wifi-password'] = dequote(parts.group(2))
        if parts.group(1) == "AUTO_WIFI_ON_INTERVAL":
            parts = re.search(r"-D(.*)\s*=\s*\"?([0-9]+).*\"?$", define)
            json_flags['wifi-on-interval'] = int(dequote(parts.group(2)))
        if parts.group(1) == "TLM_REPORT_INTERVAL_MS"  and not isRX:
            parts = re.search(r"-D(.*)\s*=\s*\"?([0-9]+).*\"?$", define)
            json_flags['tlm-interval'] = int(dequote(parts.group(2)))
        if parts.group(1) == "FAN_MIN_RUNTIME"  and not isRX:
            parts = re.search(r"-D(.*)\s*=\s*\"?([0-9]+).*\"?$", define)
            json_flags['fan-runtime'] = int(dequote(parts.group(2)))
        if parts.group(1) == "RCVR_UART_BAUD" and isRX:
            parts = re.search(r"-D(.*)\s*=\s*\"?([0-9]+).*\"?$", define)
            json_flags['rcvr-uart-baud'] = int(dequote(parts.group(2)))
        if parts.group(1) == "USE_AIRPORT_AT_BAUD":
            parts = re.search(r"-D(.*)\s*=\s*\"?([0-9]+).*\"?$", define)
            json_flags['is-airport'] = True
            if isRX:
                json_flags['rcvr-uart-baud'] = int(dequote(parts.group(2)))
            else:
                json_flags['airport-uart-baud'] = int(dequote(parts.group(2)))
    if define == "-DUNLOCK_HIGHER_POWER"  and not isRX:
        json_flags['unlock-higher-power'] = True
    if define == "-DLOCK_ON_FIRST_CONNECTION" and isRX:
        json_flags['lock-on-first-connection'] = True

def check_radio_ranges():
    if "CUSTOM_FREQ2" in radio_ranges:
        if "-DZARNITSA_RATES" not in build_flags or auto_channel != 17 or "CUSTOM_FREQ" not in radio_ranges:
            raise ValueError("CUSTOM_FREQ2 needs ZARNITSA_RATES, AUTO_TUNE=17 and CUSTOM_FREQ")
        a, b = radio_ranges["CUSTOM_FREQ"][0], radio_ranges["CUSTOM_FREQ2"][0]
        if max(a[0], b[0]) < min(a[1], b[1]):
            raise ValueError("CUSTOM_FREQ and CUSTOM_FREQ2 must be disjoint")
        # Reuse only the timed map exchange, never the adaptive pool.
        if radio_ranges["AUTO_TUNE"] not in ([(2100, 2700), (0, 0)], [a, b]):
            raise ValueError("CUSTOM_FREQ2: remove conflicting AUTO_TUNE ranges")
        radio_ranges["AUTO_TUNE"] = [a, b]
        build_flags[:] = [f for f in build_flags if not f.startswith("-DAUTO_TUNE=")]
        build_flags.append("-DAUTO_TUNE=" + string_to_ascii(f"17,{a[0]},{a[1]},{b[0]},{b[1]}"))
    if "-DZARNITSA_RATES" not in build_flags:
        return
    if auto_channel not in (0, 17) and not 6 <= auto_channel <= 12:
        raise ValueError("AUTO_TUNE: use CH6..12, 0 or 17+")
    # Match zarnitsa_link.h in kHz. Preserve the finer grid for existing
    # narrow profiles; otherwise they could cover too few bins for AUTO_TUNE.
    selected = [pair for ranges in radio_ranges.values() for pair in ranges if pair != (0, 0)]
    if "-DRegulatory_Domain_EU_CE_2400" in build_flags:
        first, step, channels = 2400400, 1000, 80
    elif selected and all(2400 <= low < high <= 2500 for low, high in selected):
        build_flags.append("-DZARNITSA_ZN2500")
        first, step, channels = 2400400, 1000, 100
    else:
        first, step, channels = 2103125, 6250, 96
    for name, ranges in radio_ranges.items():
        bins = {12}  # permanent midpoint SYNC bin
        for i, (low, high) in enumerate(ranges):
            if i == 1 and low == high == 0:
                continue
            if not 2100 <= low < high <= 2700:
                raise ValueError(f"{name}: expected 2100 <= min < max <= 2700 MHz")
            band = {ch * 24 // channels for ch in range(channels)
                    if low * 1000 <= first + step * ch < high * 1000}
            if not band:
                raise ValueError(f"{name}: no channel centres in {low}..{high} MHz")
            bins.update(band)
        if len(bins) < 4:
            raise ValueError(f"{name}: need at least four sub-bands including SYNC")
    # Public wire profile inside the authenticated image. No UID, label or
    # WiFi settings. Bump revision on incompatible protocol/timing changes.
    first_band, second_band = radio_ranges.get("AUTO_TUNE", [(0, 0), (0, 0)])
    custom = radio_ranges.get("CUSTOM_FREQ", [(0, 0)])[0]
    bind = [f for f in build_flags if re.match(r"-D\s*BINDING_RATE\b", f)]
    if bind and (len(bind) != 1 or not re.fullmatch(r"-DBINDING_RATE=(7|14|24|44|50)", bind[0])):
        raise ValueError("BINDING_RATE: expected one of 7,14,24,44,50 Hz")
    bind_hz = int(bind[0].split("=")[1]) if bind else 50
    custom2 = radio_ranges.get("CUSTOM_FREQ2", [(0, 0)])[0]
    snapshot = "-DZN_SNAPSHOT" in build_flags
    if snapshot and (fast_mask or (switch_code // 10 if switch_code else auto_channel) == 9):
        raise ValueError("SNAPSHOT: incompatible with FAST_SWITCH or three-position CH9")
    revision = SNAPSHOT_REVISION if snapshot else PLAIN_REVISION
    json_flags["zn-link"] = [revision, channels, auto_channel, *first_band, *second_band, *custom,
                             bind_hz, *custom2, switch_code, 128 if snapshot else fast_mask, env.get("GIT_SHA")]

def process_build_flag(define):
    global auto_channel, switch_code, fast_mask
    if define.startswith("-D") or define.startswith("!-D"):
        # Desktop overrides must replace a whole definition. Removing only
        # "-DFOO" from "-DFOO=..." leaves a bare "=..." compiler argument.
        option = re.fullmatch(r'(!?)-D(RELAY|FAILSAFE|TX_POWER|DISCONNECT_TIMEOUT_SEC|DEVICE_NAME|BINDING_RATE)(?:=.*)?', define)
        if option:
            name = "-D" + option[2]
            build_flags[:] = [f for f in build_flags if f.partition("=")[0] != name]
            if option[1]:
                if option[2] == "DEVICE_NAME" and "DEVICE_NAME" in env:
                    del env["DEVICE_NAME"]  # SCons Environment is not a dict
                return
        # Only process_json_flag needs the phrase. Do not pass it or the
        # derived identifier to the compiler, build cache or console.
        if "MY_BINDING_PHRASE" in define:
            return
        if "HOME_WIFI_SSID=" in define:
            parts = re.search(r"(.*)=\w*\"(.*)\"$", define)
            if parts and parts.group(2):
                define = "-DHOME_WIFI_SSID=" + string_to_ascii(parts.group(2))
        if "HOME_WIFI_PASSWORD=" in define:
            parts = re.search(r"(.*)=\w*\"(.*)\"$", define)
            if parts and parts.group(2):
                define = "-DHOME_WIFI_PASSWORD=" + string_to_ascii(parts.group(2))
        if re.match(r"!?-D\s*CUSTOM_FREQ2\b", define):
            build_flags[:] = [f for f in build_flags if not f.startswith("-DCUSTOM_FREQ2=")]
            if define == "!-DCUSTOM_FREQ2":
                radio_ranges.pop("CUSTOM_FREQ2", None)
                switch_code = 0
                return
            parts = re.fullmatch(r'-DCUSTOM_FREQ2="([0-9]+),([0-9]+),0,(0|[6-9]0|1[0-2]0)"', define)
            if not parts:
                raise ValueError('CUSTOM_FREQ2: expected "min,max,0,code" (0 or CH6..12 × 10); single radio only')
            low, high, switch_code = map(int, parts.groups())
            radio_ranges["CUSTOM_FREQ2"] = [(low, high)]
            define = f"-DCUSTOM_FREQ2={low},{high},0,{switch_code}"
        if re.match(r"!?-D\s*ZN_SNAPSHOT\b", define):
            if define not in ("-DZN_SNAPSHOT", "!-DZN_SNAPSHOT"):
                raise ValueError("ZN_SNAPSHOT takes no value")
            build_flags[:] = [f for f in build_flags if f != "-DZN_SNAPSHOT"]
            if define.startswith("!"):
                return
        if re.match(r"!?-D\s*ZN_FAST_MASK\b", define):
            build_flags[:] = [f for f in build_flags if not f.startswith("-DZN_FAST_MASK=")]
            if define == "!-DZN_FAST_MASK":
                fast_mask = 0
                return
            parts = re.fullmatch(r'-DZN_FAST_MASK=([0-9]+)', define)
            if not parts or int(parts[1]) > 127 or bin(int(parts[1])).count("1") > 4:
                raise ValueError("ZN_FAST_MASK: at most four bits for CH6..12")
            fast_mask = int(parts[1])
            define = f"-DZN_FAST_MASK={fast_mask}"
        if define == "!-DAUTO_TUNE" or define.startswith("-DAUTO_TUNE="):
            # A valueless !-D must remove the *whole* ASCII list, not just
            # the macro name. The last profile wins over user_defines.txt.
            build_flags[:] = [f for f in build_flags if f.split("=", 1)[0] != "-DAUTO_TUNE"]
            if define == "!-DAUTO_TUNE":
                auto_channel = 0
                radio_ranges.pop("AUTO_TUNE", None)
                return
            parts = re.fullmatch(r'-DAUTO_TUNE="(\d+(?:,\d+){4})"', define)
            if not parts:
                raise ValueError('Expected -DAUTO_TUNE="ch,min1,max1,min2,max2"')
            channel, low1, high1, low2, high2 = map(int, parts[1].split(","))
            radio_ranges["AUTO_TUNE"] = [(low1, high1), (low2, high2)]
            # Every value above 16 means always on, never wrap back to CH1..16.
            auto_channel = min(channel, 17)
            define = "-DAUTO_TUNE=" + string_to_ascii(f"{auto_channel},{low1},{high1},{low2},{high2}")
        if define == "!-DCUSTOM_FREQ" or define.startswith("-DCUSTOM_FREQ="):
            build_flags[:] = [f for f in build_flags if f.split("=", 1)[0] != "-DCUSTOM_FREQ"]
            if define == "!-DCUSTOM_FREQ":
                radio_ranges.pop("CUSTOM_FREQ", None)
                return
            parts = re.fullmatch(r'-DCUSTOM_FREQ="([0-9]+),([0-9]+),0"', define)
            if not parts or not 0 < int(parts[1]) < int(parts[2]) <= 4294:
                raise ValueError('Expected -DCUSTOM_FREQ="min,max,0" in MHz')
            radio_ranges["CUSTOM_FREQ"] = [(int(parts[1]), int(parts[2]))]
            define = f"-DCUSTOM_FREQ={int(parts[1])},{int(parts[2])},0"
        if "RELAY=" in define:
            parts = re.search(r"(.*)=\w*\"(.*)\"$", define)
            if parts and parts.group(2):
                define = "-DRELAY=" + string_to_ascii(parts.group(2))
        if "FAILSAFE=" in define:
            parts = re.search(r"(.*)=\w*\"(.*)\"$", define)
            if parts and parts.group(2):
                define = "-DFAILSAFE=" + string_to_ascii(parts.group(2))
        if "TX_POWER=" in define:
            parts = re.search(r"(.*)=\w*\"(.*)\"$", define)
            if parts and parts.group(2):
                define = "-DTX_POWER=" + string_to_ascii(parts.group(2))
        if "DEVICE_NAME=" in define:
            parts = re.search(r"(.*)=\w*'?\"(.*)\"'?$", define)
            if parts and parts.group(2):
                env['DEVICE_NAME'] = parts.group(2)
        if not define in build_flags:
            build_flags.append(define)

def parse_flags(path):
    global build_flags
    global json_flags
    try:
        with open(path, encoding="utf-8") as source:
            text = source.read()
    except FileNotFoundError:
        if path == "super_defines.txt":
            return
        raise
    for line in text.splitlines():
        define = line.strip()
        if not define.startswith("#"):
            check_generic_flag(define)
        process_build_flag(define)
        process_json_flag(define)
    if generic and path == "super_defines.txt" and "-DZARNITSA_VAULT_BINDING" in build_flags:
        # Fingerprint the same public input we actually parsed, before filtering
        # role-specific controls. Universal newlines match the desktop renderer.
        json_flags["zn-config"] = hashlib.sha256(text.encode("utf-8")).hexdigest()

def condense_flags():
    global build_flags
    for line in build_flags:
        # Some lines have multiple flags so this will split them and remove them all
        for flag in re.findall(r"!-D\s*[^\s]+", line):
            build_flags = [x.replace(flag,"") for x in build_flags] # remove the removal flag
            build_flags = [x.replace(flag[1:],"") for x in build_flags] # remove the flag if it matches the removal flag
    build_flags = [x for x in build_flags if (x.strip() != "")] # remove any blank items

def version_to_env():
    ver = elrs_helpers.get_git_version()
    # Branch names are not firmware versions. Keep the separate commit ID
    # for matching images and diagnostics. Monochrome CRSF uses ASCII.
    version = "Zarnitsa 1" if "-DZARNITSA_RATES" in build_flags else ver['version']
    env.Append(GIT_SHA=ver['sha'], GIT_VERSION=version)

def string_to_ascii(str):
    return ",".join(["%s" % ord(char) for char in str])

def get_git_sha():
    return string_to_ascii(env.get('GIT_SHA'))

def get_version():
    return string_to_ascii(env.get('GIT_VERSION'))

def cleanDefaultProductForTarget(target_name: str) -> None:
    from UnifiedConfiguration import clearDefaultProductForTarget
    clearDefaultProductForTarget(target_name)

json_flags['flash-discriminator'] = randint(1,2**32-1)
json_flags['wifi-on-interval'] = -1

for flag in build_flags:
    check_generic_flag(flag)
parse_flags("user_defines.txt")
if target_name != "NATIVE":
    # Native suites define their own radio; a saved desktop SWITCH profile
    # requires an SX1280 board target and must not leak into host tests.
    parse_flags("super_defines.txt")
if "-DZARNITSA_VAULT_BINDING" in build_flags:
    build_flags.remove("-DZARNITSA_VAULT_BINDING")
    if not generic:
        print("Generic build: vault binding is applied only by the Zarnitsa desktop app.")
if generic:
    # No vault input in PlatformIO. Replaced in RAM by the desktop sealing step.
    json_flags["zarnitsa-mask"] = new_uid_mask()
version_to_env()
build_flags.append("-DLATEST_COMMIT=" + get_git_sha())
build_flags.append("-DLATEST_VERSION=" + get_version())
build_flags.append("-DTARGET_NAME=" + re.sub("_VIA_.*", "", target_name))
condense_flags()
if "-DZARNITSA_RATES" in build_flags:
    # Only the flasher knows the final board before the universal build.
    # Keep dual-radio dispatch in arbitrary, directly built PIO targets.
    if not isRX and os.environ.get("ZARNITSA_SINGLE_TX") == "1":
        build_flags.append("-DZN_SINGLE_TX")
    if generic:
        # A clean checkout can build --generic without super_defines.txt.
        # Such images are sealed by the same app and need the same wire mode.
        for flag in ("-DZARNITSA_SESSION_LINK", "-DZARNITSA_AIR_CRYPTO"):
            if flag not in build_flags:
                build_flags.append(flag)
    # Shared desktop config, but the GPIO assignment belongs only to the RX.
    unused = "-DTX_POWER" if isRX else "-DRELAY"
    build_flags[:] = [flag for flag in build_flags if flag.partition("=")[0] != unused]
    if any(f.partition("=")[0] == "-DFAILSAFE" for f in build_flags):
        raise ValueError("FAILSAFE overrides are unsupported. Configure and test the flight controller failsafe.")

# Check the effective plan only after super_defines and domain overrides.
check_radio_ranges()

if '-DRADIO_SX127X=1' in build_flags or '-DRADIO_LR1121=1' in build_flags:
    # disallow setting 2400s for 900
    if '-DRADIO_SX127X=1' in build_flags and \
            (fnmatch.filter(build_flags, '*-DRegulatory_Domain_ISM_2400') or
             fnmatch.filter(build_flags, '*-DRegulatory_Domain_EU_CE_2400')):
        print_error('Regulatory_Domain 2400 not compatible with RADIO_SX127X/RADIO_LR1121')

    # require a domain be set for 900
    if not fnmatch.filter(build_flags, '*-DRegulatory_Domain*'):
        print_error('Please define a Regulatory_Domain in user_defines.txt')

    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_AU_915'):
        json_flags['domain'] = 0
    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_FCC_915'):
        json_flags['domain'] = 1
    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_EU_868'):
        json_flags['domain'] = 2
    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_IN_866'):
        json_flags['domain'] = 3
    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_AU_433'):
        json_flags['domain'] = 4
    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_EU_433'):
        json_flags['domain'] = 5
    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_US_433'):
        json_flags['domain'] = 6
    if fnmatch.filter(build_flags, '*-DRegulatory_Domain_US_433_WIDE'):
        json_flags['domain'] = 7
else:
    json_flags['domain'] = 0

# Remove ISM_2400 domain flag if not unit test, it is defined per target config
if fnmatch.filter(build_flags, '*Regulatory_Domain_ISM_2400*') and \
        target_name != "NATIVE":
    build_flags = [f for f in build_flags if "Regulatory_Domain_ISM_2400" not in f]

# Slim down the ESP8266 targets by not force-including float in scanf/printf
if env.get('PIOPLATFORM', '') == 'espressif8266':
    env.Replace(LINKFLAGS=[
        "-Os",
        "-nostdlib",
        "-Wl,--no-check-sections",
        "-Wl,-static",
        "-Wl,--gc-sections",
        "-Wl,-wrap,system_restart_local",
        "-Wl,-wrap,spi_flash_read",
        "-u", "app_entry",
        #"-u", "_printf_float",
        #"-u", "_scanf_float",
        "-u", "_DebugExceptionVector",
        "-u", "_DoubleExceptionVector",
        "-u", "_KernelExceptionVector",
        "-u", "_NMIExceptionVector",
        "-u", "_UserExceptionVector"
    ])

# Remove the default product if this is a "clean" task
if env.GetOption("clean"):
    cleanDefaultProductForTarget(target_name)

env['OPTIONS_JSON'] = json_flags
env['BUILD_FLAGS'] = build_flags

if fnmatch.filter(build_flags, '*PLATFORM_ESP32*'):
    sys.stdout.write("\u001b[32mBuilding for ESP32 Platform\n")
elif fnmatch.filter(build_flags, '*PLATFORM_ESP8266*'):
    sys.stdout.write("\u001b[32mBuilding for ESP8266/ESP8285 Platform\n")
    if fnmatch.filter(build_flags, '-DAUTO_WIFI_ON_INTERVAL*'):
        sys.stdout.write("\u001b[32mAUTO_WIFI_ON_INTERVAL = ON\n")
    else:
        sys.stdout.write("\u001b[32mAUTO_WIFI_ON_INTERVAL = OFF\n")

sys.stdout.flush()
