#pragma once

#include <stdint.h>
#if defined(TARGET_TX) || defined(UNIT_TEST)
#include <atomic>
#endif

// Radio slots, not the rate of fresh RC frames. SF12 has two bandwidths.
namespace Zarnitsa
{
constexpr uint8_t rateCount = 5;
// Allocate revisions in pairs. 8/9 have the five rates but no base-band replies.
#if defined(ZN_SNAPSHOT)
constexpr uint8_t wireRevision = 11;
#else
constexpr uint8_t wireRevision = 10;
#endif

// Personalised images already have a complete, locally provisioned UID.
// The five-byte Bind payload is a request to restore it, never a partial UID.
// It does not authenticate a peer; normal link acquisition must still succeed.
inline void makeRestoreRequest(uint8_t (&payload)[5])
{
    payload[0] = 'Z';
    payload[1] = 'N';
    payload[2] = 'B';
    payload[3] = 1;
    payload[4] = wireRevision;
}

inline bool restoreRequested(const uint8_t *payload, unsigned size, bool provisioned)
{
    return provisioned && size == 5 && payload[0] == 'Z' && payload[1] == 'N' &&
           payload[2] == 'B' && payload[3] == 1 && payload[4] == wireRevision;
}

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

// TIME: reserve every odd slot for control (every Wide AUX has an odd
// turn). A dedicated telemetry slot at phase zero already breaks the RC
// stream. Keep a guard on both sides, including across nonce wrap. At 1:2
// there is no such slot; use the existing alternating sweep instead.
constexpr bool serviceSlot(uint8_t nonce, uint8_t denom)
{
    return denom < 4 || (denom == 4 ? (nonce & 3) == 2 :
                         (nonce & 3) == 0 && (nonce & (denom - 1)) != 0);
}

// Subdivide each RF period into nearly 5 ms mixer ticks, not an unrelated
// 20 ms cadence. Respect the slower half-duplex CRSF UART limit.
constexpr uint32_t mixerPeriod(uint32_t interval, uint32_t minimum)
{
    return interval < minimum ? minimum : interval / (interval / minimum);
}

// A long handset request consumes this window; it cannot borrow bytes
// from the following RC period. Avoid switching direction for tiny tails.
constexpr unsigned replyBudget(unsigned periodBytes, unsigned received, unsigned limit)
{
    return received + 10 > periodBytes ? 0 :
           periodBytes - received < limit ? periodBytes - received : limit;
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

// Keep persisted indices 0/1/2 for 24/14/7. Indices 3/4 (44/3 Hz) are
// the same in both tables, so the conversion is its own inverse.
constexpr uint8_t reverseRate(uint8_t index)
{
    return index < 3 ? 2 - index : (index < rateCount ? index : rateCount);
}

// At 1:2 each Wide index has one odd (uplink) turn per 16 slots. Alternating
// service and RC forever would always steal the same four indices. Reverse
// the protected parity each sweep; the ordinary no-back-to-back service
// rule still applies at sweep boundaries. Acquisition SYNC takes precedence.
constexpr bool reserveWideRc(uint8_t nonce, uint8_t denom, bool wide, bool acquisitionSync)
{
    return wide && denom == 2 && !acquisitionSync && ((nonce >> 1) & 1) != ((nonce >> 4) & 1);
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
// The UI can ask for Bind while the loop is waiting for a radio IRQ.
// A subsequent ARM or disconnect cancels the request, even if still busy.
class BindRequest
{
    std::atomic<uint32_t> requested{0};

public:
    void request() { requested.store(1); }
    void cancel() { requested.store(0); }
    bool pending() const { return requested.load() != 0; }

    bool take(bool allowed, bool idle)
    {
        if (!allowed)
        {
            cancel();
            return false;
        }
        return idle && requested.exchange(0);
    }
};

// The slot interrupt can run with the flash cache off during a settings
// write. Count ticks in RAM; replay all of them, even across nonce wrap,
// once the main loop can safely call the map and session handlers again.
// reset/take run with the same-core timer stopped or interrupts masked.
class CommitSlots
{
    volatile uint32_t pending = 0;
    uint8_t traceNonce = 0;

public:
    void reset(uint8_t nonce)
    {
        pending = 0;
        traceNonce = nonce;
    }

    __attribute__((always_inline)) uint8_t tick()
    {
        ++pending;
        return ++traceNonce;
    }

    uint32_t take()
    {
        const uint32_t count = pending;
        pending = 0;
        return count;
    }
};

// If RX missed a move from 1:4 to 1:8, *every* new service slot falls
// inside its old downlink. An ordinary downlink is not an acknowledgement:
// multiples of eight still work. Reuse the disarmed SYNC echo on an odd
// uplink common to all ratios. Never spend odd slots in steady state.
class RatioRecovery
{
    static constexpr uint32_t retry = 1, sent = 0x100;
    std::atomic<uint32_t> state{0};

public:
    bool pending() const { return state.load() != 0; }

    void changed(uint8_t previous, uint8_t next)
    {
        if (previous != next)
            state.store(next >= 4 && ((previous > 1 && next > previous) || pending()) ? retry : 0);
    }

    bool due(uint8_t nonce, uint8_t denom) const
    {
        const uint32_t value = state.load();
        // Pick a phase where normal service cannot occupy the prior uplink.
        return (nonce & 3) == (denom == 4 ? 1 : 3) &&
               (value == retry || (value >= sent && uint8_t(nonce - value) >= pollWindow));
    }

    void poll(uint8_t nonce) { state.store(sent | nonce); }

    void confirm(uint8_t echo, uint8_t now)
    {
        uint32_t expected = sent | echo;
        if (uint8_t(now - echo) >= 2 && uint8_t(now - echo) < pollWindow)
            state.compare_exchange_strong(expected, 0);
    }
};

// Model Match reads the live ID even before settings are committed. Reject
// the command before publishing either copy, including the warm-boot ID.
inline bool selectModel(unsigned id, unsigned count, bool armed, uint8_t &live, int *rtc = nullptr)
{
    if (armed || id >= count)
        return false;
    live = id;
    if (rtc)
        *rtc = id;
    return true;
}

// A saved SF is a startup preference. Once a peer has replied, even losing
// telemetry is not proof that it is safe to change SF without a handshake.
class ModelRate
{
    std::atomic<bool> linked{false};

public:
    void onDownlink() { linked = true; }
    bool startup() const { return !linked; }
    uint8_t forCommit(uint8_t saved, uint8_t active) const { return startup() ? saved : active; }
};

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

inline __attribute__((always_inline)) void insertSyncHops(uint8_t *sequence)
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

// The pair must reproduce the same permutation even after a cold boot.
// Only the session protocol supplies fresh randomness; this is a local,
// deterministic shuffle, not a source of keys. Never use the shared radio RNG.
inline __attribute__((always_inline)) void buildSequence(uint32_t seed, uint8_t *sequence)
{
    uint32_t state = seed ^ 0x5a4e0001U; // ZN, generation 1
    for (unsigned pass = 0; pass < 2; ++pass)
    {
        uint8_t *block = sequence + pass * channels;
        const unsigned sync = channels / 2;
        block[0] = sync;
        for (unsigned i = 1; i < channels; ++i)
        {
            // Inside-out Fisher-Yates over positions 1..i. The counter and
            // MurmurHash3 finalizer use fixed-width arithmetic on both MCUs.
            state += 0x9e3779b9U;
            uint32_t word = state;
            word ^= word >> 16;
            word *= 0x85ebca6bU;
            word ^= word >> 13;
            word *= 0xc2b2ae35U;
            word ^= word >> 16;
            const unsigned j = 1 + (((word >> 16) * i) >> 16);
            if (j != i)
                block[i] = block[j];
            block[j] = i == sync ? 0 : i;
        }
    }
    insertSyncHops(sequence);
}
}
