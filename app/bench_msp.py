"""Small non-blocking MSP v1 reader for a flight controller USB port."""

from functools import reduce
from operator import xor
import struct


API_VERSION, FC_VARIANT, FC_VERSION = 1, 2, 3
MODE_RANGES, ADJUSTMENT_RANGES, RX_MAP = 34, 52, 64
BOXIDS, STATUS, RC, MODE_RANGES_EXTRA = 119, 101, 105, 238
INVENTORY = (API_VERSION, FC_VARIANT, FC_VERSION, RX_MAP, MODE_RANGES,
             MODE_RANGES_EXTRA, ADJUSTMENT_RANGES)
READS = frozenset((BOXIDS, STATUS, RC, *INVENTORY))


class Reader:
    def __init__(self, port):
        self.port = port
        self.pending = None
        self.deadline = 0
        self.next = BOXIDS
        self.buffer = bytearray()
        self.mask = 0
        self.profile = None
        self.active_modes = ()
        self.info = {}

    def scan(self):
        """Interleave a finite inventory with polling; resume with fresh STATUS."""
        if self.pending is not None or self.next != STATUS:
            raise ValueError("Дождитесь завершения запроса MSP.")
        self.info.clear()
        self.next = INVENTORY[0]

    def check_deadline(self, now):
        if now >= self.deadline:
            raise ValueError("Нет свежего ответа MSP. Проверьте порт и закройте конфигуратор.")

    def poll(self, now):
        """Return CH1–12 after a fresh disarmed status, or None while waiting."""
        # STATUS and RC share one deadline from the STATUS request. A stalled
        # event loop must not renew it between replies or before sending RC.
        if self.pending is None and self.next != RC:
            self.deadline = now + 600
        self.check_deadline(now)
        if self.pending is None:
            # The allowlist contains only empty, read-only MSP v1 requests.
            if self.next not in READS:
                raise ValueError("Неизвестная команда монитора.")
            request = b"$M<\0" + bytes([self.next, self.next])
            if self.port.write(request) != len(request):
                raise ValueError("Ошибка запроса MSP.")
            self.pending = self.next
        self.buffer.extend(self.port.read(512))
        if len(self.buffer) < 5:
            return None
        data = self.buffer
        if data[:3] not in (b"$M>", b"$M!") or data[4] != self.pending:
            raise ValueError("Неожиданный ответ MSP.")
        offset, size = 5, data[3]
        # The 2026 FC firmware sends 30 × 10 bytes of adjustments. MSP v1
        # Jumbo adds a little-endian length after the command, also XORed.
        if size == 255:
            if len(data) < 7:
                return None
            offset, size = 7, struct.unpack_from("<H", data, 5)[0]
            if self.pending != ADJUSTMENT_RANGES or not 255 <= size <= 512:
                raise ValueError("Неожиданный размер кадра MSP.")
        if len(data) < offset + size + 1:
            return None
        if len(data) != offset + size + 1 or reduce(xor, data[3:]):
            raise ValueError("Повреждён кадр MSP.")
        rejected = data[2] == ord("!")
        payload = bytes(data[offset:-1])
        data.clear()
        command, self.pending = self.pending, None
        self.next = STATUS
        if command in INVENTORY:
            # A valid negative response means unsupported, not "no ranges".
            self.info[command] = None if rejected else payload
            index = INVENTORY.index(command) + 1
            if index < len(INVENTORY):
                self.next = INVENTORY[index]
            return None
        if rejected:
            raise ValueError(f"Контроллер отклонил MSP {command}. Проверка остановлена.")
        if command == BOXIDS:
            if 0 not in payload or 27 not in payload or len(set(payload)) != len(payload):
                raise ValueError("Нет однозначных флагов ARM / FAILSAFE.")
            self.box_ids = payload
            self.mask = (1 << payload.index(0)) | (1 << payload.index(27))
        elif command == STATUS:
            # MSP_STATUS has four unconditional mode bytes and, on newer
            # FC firmware versions, an extension after the header at byte 15.
            extra = payload[15] & 15 if len(payload) >= 16 else 0
            flags = payload[6:10] + payload[16:16 + extra]
            if (len(payload) < 11 or len(flags) != 4 + extra or len(self.box_ids) > 8 * len(flags)
                    or int.from_bytes(flags, "little") & self.mask):
                raise ValueError("Нет подтверждения DISARM или активен failsafe.")
            if self.profile is not None and self.profile != payload[10]:
                raise ValueError("Сменился PID-профиль FC. Повторите VERIFY.")
            self.profile = payload[10]
            bits = int.from_bytes(flags, "little")
            self.active_modes = tuple(box for i, box in enumerate(self.box_ids) if bits & (1 << i))
            self.next = RC
        else:
            if len(payload) < 24 or len(payload) % 2:
                raise ValueError("Контроллер не передал CH1–12.")
            return struct.unpack_from("<12H", payload)
        return None
