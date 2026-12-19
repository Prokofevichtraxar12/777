#pragma once

#include <stdint.h>
#if defined(TARGET_TX) || defined(UNIT_TEST)
#include <atomic>
#endif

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

// Lua lists 7/14/24 Hz, the radio table is ordered fastest first.
constexpr uint8_t reverseRate(uint8_t index)
{
    return index < rateCount ? rateCount - 1 - index : rateCount;
}

#if defined(TARGET_TX) || defined(UNIT_TEST)
// The handset, RF interrupt and main loop run independently. Keep a manual
// choice out of the saved model until its last old-rate SYNC was sent.
class RateRequest
{
    static constexpr uint32_t sent = 0x100;
    std::atomic<uint32_t> state{rateCount};

public:
    bool select(uint8_t index, bool linked, bool armed)
    {
        uint32_t empty = rateCount;
        return linked && maySelect(index, armed) && state.compare_exchange_strong(empty, index);
    }

    uint8_t waiting(bool mapPending) const
    {
        const uint32_t value = state.load();
        return !mapPending && value < rateCount ? value : rateCount;
    }

    void announced(uint8_t index)
    {
        uint32_t expected = index;
        if (index < rateCount)
            state.compare_exchange_strong(expected, sent | index);
    }

    void cancel() { state.store(rateCount); }

    uint8_t take(bool linked, bool armed, bool radioIdle)
    {
        uint32_t value = state.load();
        if (!linked || armed)
            cancel();
        else if (radioIdle && (value & sent) && state.compare_exchange_strong(value, rateCount))
            return uint8_t(value);
        return rateCount;
    }
};
#endif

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

// The OTA hop index is one byte. Two shuffled passes plus rendezvous
// hops must fit. The wide plan has four evenly spaced centres per 25 MHz.
#if defined(Regulatory_Domain_EU_CE_2400)
constexpr unsigned channels = 80;
constexpr uint32_t firstHz = 2400400000UL;
constexpr uint32_t stepHz = 1000000UL;
constexpr uint32_t centerHz = 2440000000UL;
#elif defined(ZARNITSA_ZN2500)
constexpr unsigned channels = 100;
constexpr uint32_t firstHz = 2400400000UL;
constexpr uint32_t stepHz = 1000000UL;
constexpr uint32_t centerHz = 2450000000UL;
#else
constexpr unsigned channels = 96;
constexpr uint32_t stepHz = 6250000UL;
constexpr uint32_t firstHz = 2100000000UL + stepHz / 2;
constexpr uint32_t centerHz = 2400000000UL;
#endif
constexpr uint32_t lastHz = firstHz + (channels - 1) * stepHz;

// Insert rendezvous hops between groups of ten shuffled channels.
// Work backwards so no scratch buffer is required or channel skipped.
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
