#pragma once

#include "zarnitsa_link.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace Zarnitsa
{
// One writer (slot ISR), read only after timer and radio stop in Wi-Fi
// mode. No packet payloads, channel values, identifiers or flash writes.
enum TraceKind : uint8_t
{
    missed, rc, sync, data, control, telemetry, inhibited, noInput, lbt, saving
};

struct TraceEvent
{
    uint32_t ms;
    uint16_t age;
    uint8_t nonce, hz, denom;
    TraceKind kind;
    uint8_t channel;
    int8_t noise;
};
static_assert(sizeof(TraceEvent) == 12, "Check trace RAM budget");

constexpr uint16_t traceAge(uint32_t elapsed)
{
    return elapsed >= 65534 ? 65534 : elapsed;
}

struct Trace
{
    static constexpr unsigned capacity = 256;
    TraceEvent entries[capacity];
    uint32_t total = 0;

    void ICACHE_RAM_ATTR record(uint32_t ms, uint8_t nonce, uint32_t interval, uint8_t denom,
                               TraceKind kind, uint8_t channel, int8_t noise, uint16_t age)
    {
        // Also used during flash commits: no division or flash table in the ISR.
        const uint8_t hz = interval == periodUs(24) ? 24 : interval == periodUs(14) ? 14 :
                           interval == periodUs(7) ? 7 : interval == periodUs(44) ? 44 :
                           interval == periodUs(3) ? 3 : 0;
        entries[total % capacity] = {ms, age, nonce, hz, denom, kind, channel, noise};
        ++total;
    }

    unsigned count() const { return total < capacity ? total : capacity; }
    const TraceEvent &at(unsigned index) const { return entries[(total - count() + index) % capacity]; }
};
extern Trace trace;

// Streaming response with a private cursor per HTTP client, including
// clients requesting less than one JSON row per callback.
class TraceStream
{
    const Trace &log;
    unsigned index = 0;
    size_t offset = 0, length;
    char buffer[160];

public:
    TraceStream(const Trace &source, const char *role) : log(source)
    {
        length = snprintf(buffer, sizeof(buffer),
            "{\"version\":1,\"role\":\"%s\",\"first_hz\":%lu,\"step_hz\":%lu,"
            "\"channels\":%u,\"total\":%lu,\"events\":[",
            role, (unsigned long)firstHz, (unsigned long)stepHz, channels, (unsigned long)log.total);
    }

    size_t operator()(uint8_t *out, size_t limit, size_t)
    {
        size_t written = 0;
        while (written < limit)
        {
            if (offset == length)
            {
                if (index > log.count()) break;
                if (index == log.count())
                    length = snprintf(buffer, sizeof(buffer), "]}");
                else
                {
                    const auto &e = log.at(index);
                    length = snprintf(buffer, sizeof(buffer), "%s[%lu,%d,%d,%d,%d,%d,%d,%d]",
                        index ? "," : "", (unsigned long)e.ms, e.nonce, e.hz, e.denom,
                        int(e.kind), e.channel, e.noise, e.age);
                }
                ++index;
                offset = 0;
            }
            const size_t n = length - offset < limit - written ? length - offset : limit - written;
            memcpy(out + written, buffer + offset, n);
            written += n;
            offset += n;
        }
        return written;
    }
};
}
