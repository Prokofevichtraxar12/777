#pragma once

#include <stdint.h>

// Radio slots, not the rate of fresh RC frames. All three profiles use the
// same SX1280 LoRa PHY. A receiver can decode SYNC before it knows the period.
namespace Zarnitsa
{
constexpr uint8_t rateCount = 3;
constexpr uint8_t defaultRate = 0; // 24 Hz
constexpr uint32_t bindingUs = 20000;
constexpr uint32_t replyDelayUs = 2000;
constexpr uint16_t airtimeUs = 10798;
constexpr uint8_t hopInterval = 2;

constexpr uint8_t validRate(uint8_t index)
{
    return index < rateCount ? index : defaultRate;
}

constexpr uint32_t periodUs(uint8_t hz)
{
    return (1000000UL + hz / 2) / hz;
}

constexpr bool maySelect(uint8_t index, bool armed)
{
    return !armed && index < rateCount;
}

constexpr bool quietWindow(uint32_t sinceTock, uint32_t period)
{
    return sinceTock > airtimeUs + 1000U && sinceTock < period - replyDelayUs - airtimeUs - 1000U;
}

constexpr uint8_t uplinkNonce(uint8_t current, bool replyWindow, bool binding)
{
    return replyWindow || binding ? current : uint8_t(current + 1);
}

// The reply finishes before the nominal telemetry tick. TX opens the
// telemetry nonce on TX_DONE, RX can prepare the next hop just after RX_DONE.
static_assert(2 * airtimeUs + replyDelayUs < periodUs(24), "Not enough time for telemetry");

// Insert rendezvous hops *between* groups of ten shuffled channels.
// Two original 80-channel cycles fit in 174 entries; work backwards so
// no scratch buffer is required and no original channel is skipped.
constexpr unsigned channels = 80;
constexpr unsigned group = 10;
constexpr unsigned expanded = channels + (channels - 2) / group;
constexpr unsigned sequenceLength = 2 * expanded;

inline void insertSyncHops(uint8_t *sequence)
{
    for (int block = 1; block >= 0; --block)
    {
        const uint8_t *src = sequence + block * channels;
        uint8_t *dst = sequence + block * expanded;
        for (int i = channels - 1; i > 0; --i)
        {
            const unsigned pos = i + (i - 1) / group;
            dst[pos] = src[i];
            if ((i - 1) % group == 0)
                dst[pos - 1] = src[0];
        }
    }
}
}
