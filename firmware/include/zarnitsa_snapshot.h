#pragma once

#include "crsf_protocol.h"

namespace Zarnitsa
{
// 6 bits after ACK. Codes 0..53 are absolute states, not deltas. Each
// secondary code carries its own address: neither end depends on a cursor
// advancing in lockstep through telemetry, service slots or lost packets.
constexpr uint8_t snapshotStates = 3 * 3 * 3 * 2;
constexpr uint8_t snapshotInvalid = snapshotStates + 3 * 3;
static_assert(snapshotInvalid == 63, "SNAPSHOT must leave one reserved code");

// Revision 5 has exactly four working RF modes (40..43). Preserve the
// CRSF power report in SYNC rather than consuming a fast switch turn.
constexpr uint8_t snapshotSync(uint8_t rate, uint8_t power)
{
    return 0xc0 | ((power & 15) << 2) | (rate & 3);
}

constexpr uint8_t snapshotRate(uint8_t tag) { return 40 + (tag & 3); }
constexpr uint8_t snapshotPower(uint8_t tag) { return (tag >> 2) & 15; }

inline uint8_t trit(uint32_t value)
{
    return value < 592 ? 0 : value > 1392 ? 2 : 1;
}

inline uint16_t ICACHE_RAM_ATTR tritValue(uint8_t value)
{
    return value == 1 ? CRSF_CHANNEL_VALUE_MID : BIT_to_CRSF(value == 2);
}

// Form a single atomic publication from the handset's private, complete
// CRSF frame. Never read four switches individually across the ISR boundary.
inline uint32_t snapshotInput(const uint32_t *ch)
{
    uint32_t word = ((trit(ch[5]) * 3 + trit(ch[6])) * 3 + trit(ch[7])) * 2 + CRSF_to_BIT(ch[8]);
    for (unsigned i = 0; i < 3; ++i)
        word |= uint32_t(snapshotStates + 3 * i + trit(ch[9 + i])) << (8 * (i + 1));
    return word;
}

struct SnapshotSender
{
    uint8_t secondary = 0;
    uint8_t primaryCount = 0;
    uint8_t previous = snapshotInvalid;
    uint8_t warmup = 3;

    uint8_t ICACHE_RAM_ATTR next(uint32_t word)
    {
        const uint8_t primary = word;
        // Acquire all 12 channels in six RC frames. In steady state leave
        // one refresh in four for CH10..12. A simultaneous change can
        // preempt a refresh once; even constant motion cannot starve it.
        if (primaryCount >= (warmup ? 1 : 3) ||
            (!warmup && primaryCount >= 2 && previous == primary))
        {
            const uint8_t code = word >> (8 * (secondary + 1));
            secondary = secondary == 2 ? 0 : secondary + 1;
            primaryCount = 0;
            if (warmup)
                --warmup;
            return code;
        }
        ++primaryCount;
        previous = primary;
        return primary;
    }
};
}
