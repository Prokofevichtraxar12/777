#pragma once

#include <stdint.h>

// GetPacketStatus LoRa: half-dB RSSI magnitude and signed quarter-dB
// SNR. Correct in a wide accumulator, before either the driver's signed
// byte or the 7-bit LinkStats magnitude can wrap. Preserve existing
// rounding for all readings in range.
inline __attribute__((always_inline)) int8_t sx1280PacketRssi(uint8_t raw, int8_t snr)
{
    const int16_t dbm = -int16_t(raw / 2) + (snr < 0 ? snr / 4 : 0);
    return dbm < -127 ? -127 : int8_t(dbm);
}

// High sensitivity enables two additional gain stages; leave AGC and all
// unrelated register bits alone. Only performed during radio startup.
template<typename Hal, typename Radio>
bool sx1280HighSensitivity(Hal &bus, Radio radio)
{
    constexpr uint16_t address = 0x0891;
    constexpr uint8_t mask = 0xc0;
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        const uint8_t value = bus.ReadRegister(address, radio);
        bus.WriteRegister(address, value | mask, radio);
        if ((bus.ReadRegister(address, radio) & mask) == mask)
            return true;
    }
    return false;
}
