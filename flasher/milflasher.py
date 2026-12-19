#!/usr/bin/env python3
"""
«Зарница 1» — сборка и запись прошивки с AUTO_TUNE для:
  tx12    — RadioMaster TX12 MK2 Internal 2.4GHz TX (ESP32 + SX1280)
  micro1w — BETAFPV 2.4GHz 1W Micro TX (ESP32 + SX1280)
  sb_nano — SpeedyBee Nano 2.4GHz RX (ESP8285 + SX1280)
  bf_nano — BETAFPV 2.4GHz Nano RX (ESP8285 + SX1280)

Примеры:
  python milflasher.py build tx12
  python milflasher.py flash tx12 --port COM5
  python milflasher.py flash sb_nano --port /dev/ttyUSB0 --erase
  python milflasher.py flash tx12 --wifi --address 10.0.0.1
  python milflasher.py all sb_nano --port COM7
"""

import argparse
import gzip
import os
import shutil
import subprocess
import sys

FLASHER_DIR = os.path.dirname(os.path.abspath(__file__))
FIRMWARE_DIR = os.path.normpath(os.path.join(FLASHER_DIR, '..', 'firmware'))
OUT_DIR = os.path.join(FLASHER_DIR, 'out')

PRESETS = {
    'tx12': {
        'description': 'RadioMaster TX12 MK2 Internal 2.4GHz TX',
        'pio_env': 'Unified_ESP32_2400_TX_via_UART',
        'target': 'radiomaster.tx_2400.tx12',
        'platform': 'esp32',
    },
    'micro1w': {
        'description': 'BETAFPV 2.4GHz 1W Micro TX',
        'pio_env': 'Unified_ESP32_2400_TX_via_UART_BETAFPV',
        'target': 'betafpv.tx_2400.micro1w',
        'platform': 'esp32',
    },
    'sb_nano': {
        'description': 'SpeedyBee Nano 2.4GHz RX',
        'pio_env': 'Unified_ESP8285_2400_RX_via_UART',
        'target': 'speedybee.rx_2400.ss24d',
        'platform': 'esp8266',
    },
    'bf_nano': {
        'description': 'BETAFPV 2.4GHz Nano RX',
        'pio_env': 'Unified_ESP8285_2400_RX_via_UART_BETAFPV',
        'target': 'betafpv.rx_2400.nano',
        'platform': 'esp8266',
    },
}

BAUD_RATE = 460800


def die(msg):
    sys.stderr.write('\nОШИБКА: %s\n' % msg)
    sys.exit(1)


def run(cmd, cwd=None, *, stdin_data=None, env=None):
    print('+ %s' % ' '.join(cmd))
    # A terminal would trigger interactiveProductSelect before we apply the preset.
    result = subprocess.run(cmd, cwd=cwd, input=stdin_data, env=env,
                            stdin=subprocess.DEVNULL if stdin_data is None else None)
    if result.returncode != 0:
        die('команда завершилась с кодом %d' % result.returncode)


def find_pio():
    # Launching the GUI with a venv's Python does not necessarily activate its PATH.
    for name in ('pio', 'platformio'):
        path = shutil.which(name, path=os.path.dirname(sys.executable)) or shutil.which(name)
        if path:
            return path
    die('PlatformIO не найден. Установите зависимости: pip install -r requirements.txt')


def build_dir(preset):
    return os.path.join(FIRMWARE_DIR, '.pio', 'build', PRESETS[preset]['pio_env'])


def read_configuration(firmware_bin):
    """Сохраняем имя устройства и параметры до записи конфигурации платы."""
    sys.path.insert(0, os.path.join(FIRMWARE_DIR, 'python'))
    from UnifiedConfiguration import findFirmwareEnd
    with open(firmware_bin, 'rb') as f:
        name_offset = findFirmwareEnd(f) + 128
        f.seek(name_offset)
        device_name = f.read(16)
        raw = f.read(512)
    return name_offset, device_name, raw.split(b'\0', 1)[0]


def build(preset, generic=False):
    pio_env = PRESETS[preset]['pio_env']
    print('=== Сборка %s (%s) ===' % (preset, PRESETS[preset]['description']))
    env = os.environ.copy()
    env.pop('ZARNITSA_BINDING_ID', None)
    if preset in ('tx12', 'micro1w'):
        env['ZARNITSA_SINGLE_TX'] = '1'
    if generic:
        env['ZARNITSA_GENERIC_BUILD'] = '1'
    run([find_pio(), 'run', '-e', pio_env], cwd=FIRMWARE_DIR, env=env)

    firmware_bin = os.path.join(build_dir(preset), 'firmware.bin')
    if not os.path.isfile(firmware_bin):
        die('не найден %s' % firmware_bin)

    name_offset, device_name, options = read_configuration(firmware_bin)
    run([sys.executable,
         os.path.join('python', 'UnifiedConfiguration.py'),
         '--target', PRESETS[preset]['target'],
         '--options-stdin',
         firmware_bin], cwd=FIRMWARE_DIR, stdin_data=options, env=env)
    # UnifiedConfiguration replaces the Lua name with the board default.
    # Preserve an explicit DEVICE_NAME, but not the bare build's placeholder.
    if device_name.rstrip(b'\0') not in (b'', b'Unified'):
        with open(firmware_bin, 'r+b') as f:
            f.seek(name_offset)
            f.write(device_name)

    if generic:
        return firmware_bin  # Only the app's separate sealing step writes to out/.

    os.makedirs(OUT_DIR, exist_ok=True)
    out_bin = os.path.join(OUT_DIR, '%s.bin' % preset)
    shutil.copyfile(firmware_bin, out_bin)

    print('=== Готово: %s ===' % out_bin)
    return out_bin


def esptool_cmd(args):
    try:
        import esptool
        esptool.main(args)
        return
    except ImportError:
        pass
    except SystemExit as e:
        if e.code not in (0, None):
            die('esptool завершился с кодом %s' % e.code)
        return
    tool = shutil.which('esptool') or shutil.which('esptool.py')
    if not tool:
        die('esptool не найден. Установите зависимости: pip install -r requirements.txt')
    run([tool] + args)


def uart_args(preset, port, erase, out_bin, bdir):
    platform = PRESETS[preset]['platform']
    if platform == 'esp8266':
        args = ['--chip', 'esp8266', '--port', port, '--baud', str(BAUD_RATE),
                '--after', 'soft_reset', 'write_flash']
        if erase:
            args.append('--erase-all')
        args += ['0x0000', out_bin]
    else:
        args = ['--chip', 'esp32', '--port', port, '--baud', str(BAUD_RATE),
                '--after', 'hard_reset', 'write_flash', '-z',
                '--flash_mode', 'dio', '--flash_freq', '40m', '--flash_size', 'detect',
                '0x1000', os.path.join(bdir, 'bootloader.bin'),
                '0x8000', os.path.join(bdir, 'partitions.bin'),
                '0xe000', os.path.join(bdir, 'boot_app0.bin'),
                '0x10000', out_bin]
        if erase:
            args.insert(args.index('write_flash') + 1, '--erase-all')
    return args


def flash_uart(preset, port, erase):
    out_bin = os.path.join(OUT_DIR, '%s.bin' % preset)
    if not os.path.isfile(out_bin):
        die('сначала выполните: python milflasher.py build %s' % preset)
    bdir = build_dir(preset)
    if PRESETS[preset]['platform'] == 'esp32':
        for extra in ('bootloader.bin', 'partitions.bin', 'boot_app0.bin'):
            if not os.path.isfile(os.path.join(bdir, extra)):
                die('не найден %s в %s — выполните build заново' % (extra, bdir))
    print('=== Прошивка %s через UART (%s) ===' % (preset, port))
    esptool_cmd(uart_args(preset, port, erase, out_bin, bdir))
    print('=== Прошивка завершена ===')


def post_update(address, image, force):
    import requests
    size = len(image)
    fields = {}
    if force:
        fields['force'] = (None, '1')
    fields['data'] = ('firmware.bin', image, 'application/octet-stream')
    url = 'http://%s/update' % address
    print(' ** Загрузка на %s (%d байт)%s' % (url, size, ' [force]' if force else ''))
    resp = requests.post(url, files=fields, headers={'X-FileSize': str(size)}, timeout=120,
                         allow_redirects=False)
    resp.raise_for_status()
    return resp.json()


def flash_wifi(preset, address, force):
    out_bin = os.path.join(OUT_DIR, '%s.bin' % preset)
    if not os.path.isfile(out_bin):
        die('сначала выполните: python milflasher.py build %s' % preset)

    board = PRESETS[preset]
    # Both TX boards share a target, as do both RX boards. A target match
    # alone cannot distinguish the layouts, and gzip skips that check.
    if not force:
        import requests
        try:
            info = requests.get('http://%s/config' % address, timeout=10, allow_redirects=False)
            product = info.json()['settings']['product_name'] if info.status_code == 200 else None
        except (requests.RequestException, ValueError, KeyError, TypeError):
            product = None
        if not product:
            die('не удалось проверить модель по WiFi; проверьте плату и используйте UART')
        if product != board['description']:
            die('модель не совпадает с выбранной; проверьте сеть и профиль платы')

    with open(out_bin, 'rb') as f:
        image = f.read()
    if board['platform'] == 'esp8266':
        # UART builds don't refresh any .gz sidecar. Compress the current BIN.
        image = gzip.compress(image, compresslevel=9)

    print('=== Прошивка %s по WiFi ===' % preset)
    print('Устройство должно быть в режиме WiFi-обновления (сеть Zarnitsa TX или Zarnitsa RX).')
    result = post_update(address, image, force)
    if result.get('status') == 'mismatch':
        die('модель не совпадает с образом. Проверьте плату и профиль прошивки.')
    if result.get('status') != 'ok':
        die('устройство ответило: %s' % result.get('msg', ''))
    print('=== Успешно: %s ===' % result.get('msg', ''))


def main():
    parser = argparse.ArgumentParser(description='«Зарница 1» — сборка и прошивка TX12 / BETAFPV Micro 1W и Nano RX от SpeedyBee или BETAFPV (AUTO_TUNE)')
    parser.add_argument('action', choices=['build', 'flash', 'all', 'seal', 'flash-private', 'verify-pair'], help='build — только сборка, flash — только прошивка, all — сборка + прошивка; seal, verify-pair и flash-private — внутренние команды приложения')
    parser.add_argument('--receiver', choices=['sb_nano', 'bf_nano'], help='приёмник для verify-pair')
    parser.add_argument('--generic', action='store_true', help='только для build: сборка без секретов для приложения')
    parser.add_argument('preset', choices=list(PRESETS.keys()), help='; '.join(
        f"{key} — {board['description']}" for key, board in PRESETS.items()))
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--port', help='COM-порт для прошивки по UART (например COM5 или /dev/ttyUSB0)')
    group.add_argument('--wifi', action='store_true', help='прошивка по WiFi вместо UART')
    parser.add_argument('--address', default='10.0.0.1', help='IP устройства в режиме WiFi-обновления (по умолчанию 10.0.0.1)')
    parser.add_argument('--erase', action='store_true', help='полное стирание flash перед прошивкой (только UART)')
    parser.add_argument('--force', action='store_true', help='принудительная прошивка при несовпадении таргета (только WiFi)')
    args = parser.parse_args()

    if args.generic and args.action != 'build':
        parser.error('--generic доступен только для build')
    if args.action == 'verify-pair':
        import struct
        from pathlib import Path
        from cryptography.exceptions import InvalidTag
        sys.path.insert(0, os.path.join(FIRMWARE_DIR, 'python'))
        from pair_check import EXPECTATION, unpack_expectation, verify_pair
        if not args.receiver:
            parser.error('укажите --receiver')
        material = sys.stdin.buffer.read(64 + EXPECTATION.size + 1)
        if len(material) != 64 + EXPECTATION.size:
            raise SystemExit(2)
        try:
            verify_pair(args.preset, args.receiver, PRESETS, Path(OUT_DIR),
                        material[:64], unpack_expectation(material[64:]))
        except (OSError, InvalidTag):
            raise SystemExit(3) from None
        except (ValueError, TypeError, KeyError, struct.error):
            raise SystemExit(4) from None
        return
    if args.action in ('seal', 'flash-private'):
        if args.force or (args.action == 'flash-private' and not (args.wifi or args.port)):
            parser.error('укажите --port или --wifi, без --force')
        sys.path.insert(0, os.path.join(FIRMWARE_DIR, 'python'))
        from private_firmware import process
        process(args, PRESETS[args.preset], build_dir(args.preset), OUT_DIR, uart_args)
        return
    if args.action in ('build', 'all'):
        build(args.preset, args.generic)
    if args.action in ('flash', 'all'):
        if args.wifi:
            flash_wifi(args.preset, args.address, args.force)
        else:
            if not args.port:
                die('укажите --port для UART или --wifi для прошивки по воздуху')
            flash_uart(args.preset, args.port, args.erase)


if __name__ == '__main__':
    main()
