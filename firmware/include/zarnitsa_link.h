#pragma once

#include <stdint.h>
#if defined(TARGET_TX) || defined(UNIT_TEST)
#include <atomic>
#endif

// Radio slots, not the rate of fresh RC frames. Each rate has its own LoRa SF.
namespace Zarnitsa
{
constexpr uint8_t rateCount = 4;
constexpr uint8_t defaultRate = 0; // 24 Hz
constexpr uint32_t replyDelayUs = 1000; // RX_DONE to TOCK, before the next preamble
constexpr uint8_t hopInterval = 2;
constexpr unsigned group = 10; // maximum non-SYNC hops between rendezvous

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

// Match the TX stale-channel cutoff. Before the very first handset frame
// the default false ARM bit is not a disarm command.
constexpr bool handsetReady(uint32_t lastRc, uint32_t now)
{
    return lastRc != 0 && uint32_t(now - lastRc) <= 1000000U;
}

// Keep persisted indices 0/1/2 for 24/14/7. The new 44 Hz entry is last
// in both the radio table and Lua, so the conversion is its own inverse.
constexpr uint8_t reverseRate(uint8_t index)
{
    return index < 3 ? 2 - index : (index < rateCount ? index : rateCount);
}

// A poll is a normal SYNC at the *current* SF, never a request to disarm.
// Only a subsequently decoded RC frame can authorize the receiver's reply.
constexpr uint8_t rateReadyKind = 3; // distinct from map report/proposal/confirmation
constexpr uint8_t pollWindow = 40; // > two 1:16 reply opportunities, below nonce half-range

class RateReadiness
{
    enum Phase : uint8_t { idle, polled, ready };
    Phase phase = idle;
    uint8_t pollNonce = 0;

public:
    void cancel() { phase = idle; }

    void poll(uint8_t nonce)
    {
        pollNonce = nonce;
        phase = polled;
    }

    void receivedRC(bool armed, bool complete)
    {
        if (armed)
            cancel();
        else if (phase == polled && complete)
            phase = ready;
    }

    void expire(uint8_t now)
    {
        if (phase != idle && uint8_t(now - pollNonce) >= pollWindow)
            cancel();
    }

    bool reply(uint8_t now, uint8_t &echo)
    {
        expire(now);
        if (phase != ready)
            return false;
        echo = pollNonce;
        cancel();
        return true;
    }
};

#if defined(TARGET_TX) || defined(UNIT_TEST)
// The handset, RF interrupt and main loop run independently. Keep a manual
// choice out of the saved model until its last old-rate SYNC was sent.
class RateRequest
{
    // Atomic snapshot: rate index, phase, poll nonce. A late reply cannot
    // resurrect a request cancelled by ARM or a disconnect.
    static constexpr uint32_t queued = 0x100, polling = 0x200, ready = 0x300, sent = 0x400;
    static constexpr uint32_t timedOut = rateCount + 1;
    static constexpr uint32_t phaseMask = 0xff00;
    std::atomic<uint32_t> state{rateCount};

    static constexpr uint32_t stamped(uint32_t phase, uint8_t index, uint8_t nonce)
    {
        return phase | index | (uint32_t(nonce) << 16);
    }

public:
    bool select(uint8_t index, bool linked, bool armed, uint8_t now)
    {
        uint32_t empty = state.load();
        return linked && maySelect(index, armed) && (empty == rateCount || empty == timedOut) &&
               state.compare_exchange_strong(empty, stamped(queued, index, now));
    }

    bool pending() const { return (state.load() & phaseMask) != 0; }
    bool expired() const { return state.load() == timedOut; }

    bool startPoll(uint8_t nonce)
    {
        uint32_t expected = state.load();
        return (expected & phaseMask) == queued &&
               state.compare_exchange_strong(expected, stamped(polling, uint8_t(expected), nonce));
    }

    void confirm(uint8_t echo, uint8_t now)
    {
        uint32_t expected = state.load();
        if ((expected & phaseMask) == polling && uint8_t(expected >> 16) == echo &&
            uint8_t(now - echo) >= 2 && uint8_t(now - echo) < pollWindow)
            state.compare_exchange_strong(expected, stamped(ready, uint8_t(expected), now));
    }

    void expire(uint8_t now)
    {
        uint32_t expected = state.load();
        const uint32_t phase = expected & phaseMask;
        if (phase && phase != sent && uint8_t(now - (expected >> 16)) >= pollWindow)
            state.compare_exchange_strong(expected, timedOut);
    }

    uint8_t waiting(bool mapPending) const
    {
        const uint32_t value = state.load();
        return !mapPending && (value & phaseMask) == ready ? uint8_t(value) : rateCount;
    }

    void announced(uint8_t index)
    {
        uint32_t expected = state.load();
        if ((expected & phaseMask) == ready && uint8_t(expected) == index)
            state.compare_exchange_strong(expected, sent | index);
    }

    void cancel() { state.store(rateCount); }

    uint8_t take(bool linked, bool armed, bool radioIdle)
    {
        uint32_t value = state.load();
        if (!linked || armed)
            cancel();
        else if (radioIdle && (value & phaseMask) == sent && state.compare_exchange_strong(value, rateCount))
            return uint8_t(value);
        return rateCount;
    }
};
#endif

// At least one complete rendezvous gap, plus margin for a partial frame
// on entry and for the second slot of a SYNC hop.
constexpr uint32_t scanDwellMs(uint32_t period)
{
    return ((group + 3) * hopInterval * period + 999) / 1000;
}

constexpr bool scanDue(uint32_t elapsedMs, uint32_t period, bool disconnected,
                       bool binding, bool lockedArmed)
{
    return disconnected && !binding && !lockedArmed && elapsedMs >= scanDwellMs(period);
}

// Sample the current channel just after RX_DONE, not halfway through the
// following packet. Reject displaced TOCKs and the receiver's own TX slots.
constexpr bool quietWindow(uint32_t sinceTock, uint32_t period, uint32_t airtime, bool telemetry)
{
    return !telemetry && airtime + replyDelayUs + sinceTock + 500U < period;
}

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
