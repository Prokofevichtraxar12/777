#pragma once

#include "common.h"
#include "crsf_protocol.h"
#include <atomic>
#include <cstring>
#if defined(TARGET_NATIVE)
#include <mutex>
#endif

namespace Zarnitsa
{
constexpr bool validRcSize(unsigned size)
{
    return size == CRSF_FRAME_SIZE(sizeof(crsf_channels_t)) ||
           size == CRSF_FRAME_SIZE(sizeof(crsf_channels_t)) + 1;
}

// The RF ISR must sample sticks, resolved ARM (possibly a CRSF status
// bit), AUX and freshness from the same handset frame. Never hold the
// input lock during packing, callbacks, SPI or a UART operation.
struct RcFrame
{
    uint32_t channels[12];
    uint32_t received;
};

class RcInput
{
    // Only CH1–12 go over the air. Local switches can also use CH13–16.
    uint32_t channels[CRSF_NUM_CHANNELS] = {};
    unsigned available = 0;
    std::atomic<uint32_t> received{0};
#if defined(PLATFORM_ESP32)
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
#elif defined(TARGET_NATIVE)
    std::mutex mux;
#endif

public:
    void publish(const uint32_t *source, unsigned count, bool armed, uint32_t now)
    {
#if defined(PLATFORM_ESP32)
        portENTER_CRITICAL(&mux);
#elif defined(TARGET_NATIVE)
        std::lock_guard<std::mutex> guard(mux);
#else
        noInterrupts();
#endif
        available = count < CRSF_NUM_CHANNELS ? count : CRSF_NUM_CHANNELS;
        for (unsigned i = 0; i < available; ++i)
            channels[i] = source[i];
        channels[4] = BIT_to_CRSF(armed);
        received.store(now, std::memory_order_release);
#if defined(PLATFORM_ESP32)
        portEXIT_CRITICAL(&mux);
#elif !defined(TARGET_NATIVE)
        interrupts();
#endif
    }

    uint32_t ICACHE_RAM_ATTR timestamp() const
    {
        return received.load(std::memory_order_acquire);
    }

    // Once stale, a sample must stay stale across the next micros() wrap.
    // A later publication racing the expiry must survive.
    void ICACHE_RAM_ATTR expire(uint32_t sampled)
    {
        received.compare_exchange_strong(sampled, 0);
    }

    // Main-loop readers must not pair a previous timestamp with a switch
    // that is still being copied from the next (possibly shorter) frame.
    uint32_t readChannel(unsigned index, uint32_t &sampledAt)
    {
#if defined(PLATFORM_ESP32)
        portENTER_CRITICAL(&mux);
#elif defined(TARGET_NATIVE)
        std::lock_guard<std::mutex> guard(mux);
#else
        noInterrupts();
#endif
        sampledAt = timestamp();
        const uint32_t value = index < available ? channels[index] : CRSF_CHANNEL_VALUE_UNSET;
#if defined(PLATFORM_ESP32)
        portEXIT_CRITICAL(&mux);
#elif !defined(TARGET_NATIVE)
        interrupts();
#endif
        return value;
    }

    void ICACHE_RAM_ATTR readFromISR(RcFrame &frame)
    {
#if defined(PLATFORM_ESP32)
        portENTER_CRITICAL_ISR(&mux);
#elif defined(TARGET_NATIVE)
        std::lock_guard<std::mutex> guard(mux);
#endif
        frame.received = timestamp();
        memcpy(frame.channels, channels, sizeof(frame.channels));
#if defined(PLATFORM_ESP32)
        portEXIT_CRITICAL_ISR(&mux);
#endif
    }
};
}
