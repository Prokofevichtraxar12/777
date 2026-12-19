"""Small non-blocking MSP v1 reader for a Betaflight USB port."""

from functools import reduce
from operator import xor
import struct


BOXIDS, STATUS, RC = 119, 101, 105


class Reader:
    def __init__(self, port):
        self.port = port
        self.pending = None
        self.next = BOXIDS
        self.buffer = bytearray()
        self.mask = 0

    def poll(self, now):
        """Return CH1–12 after a fresh disarmed status, or None while waiting."""
        if self.pending is None:
            # Only these three empty read requests can go on the wire.
            if self.next not in (BOXIDS, STATUS, RC):
                raise ValueError("Неизвестная команда монитора.")
            request = b"$M<\0" + bytes([self.next, self.next])
            if self.port.write(request) != len(request):
                raise ValueError("Ошибка запроса MSP.")
            self.pending = self.next
            self.deadline = now + 600
        if now >= self.deadline:
            raise ValueError("Нет ответа MSP. Проверьте порт и закройте конфигуратор.")
        self.buffer.extend(self.port.read(512))
        if len(self.buffer) < 5:
            return None
        data = self.buffer
        if data[:3] != b"$M>" or data[4] != self.pending:
            raise ValueError("Неожиданный ответ MSP.")
        if len(data) < 6 + data[3]:
            return None
        if len(data) != 6 + data[3] or reduce(xor, data[3:]):
            raise ValueError("Повреждён кадр MSP.")
        payload = data[5:-1]
        data.clear()
        command, self.pending = self.pending, None
        self.next = STATUS
        if command == BOXIDS:
            if payload.count(0) != 1 or payload.count(27) != 1:
                raise ValueError("Нет однозначных флагов ARM / FAILSAFE.")
            self.mask = (1 << payload.index(0)) | (1 << payload.index(27))
        elif command == STATUS:
            # MSP_STATUS has four unconditional mode bytes and, on newer
            # Betaflight versions, an extension after the header at byte 15.
            extra = payload[15] & 15 if len(payload) >= 16 else 0
            flags = payload[6:10] + payload[16:16 + extra]
            if (len(payload) < 11 or len(flags) != 4 + extra or self.mask.bit_length() > 8 * len(flags)
                    or int.from_bytes(flags, "little") & self.mask):
                raise ValueError("Нет подтверждения DISARM или активен failsafe.")
            self.next = RC
        else:
            if len(payload) < 24 or len(payload) % 2:
                raise ValueError("Контроллер не передал CH1–12.")
            return struct.unpack_from("<12H", payload)
        return None
