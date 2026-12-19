#pragma once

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
    uint32_t channels[12] = {};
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
        for (unsigned i = 0; i < 12 && i < count; ++i)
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

    void ICACHE_RAM_ATTR readFromISR(RcFrame &frame)
    {
#if defined(PLATFORM_ESP32)
        portENTER_CRITICAL_ISR(&mux);
#elif defined(TARGET_NATIVE)
        std::lock_guard<std::mutex> guard(mux);
#endif
        frame.received = timestamp();
        memcpy(frame.channels, channels, sizeof(channels));
#if defined(PLATFORM_ESP32)
        portEXIT_CRITICAL_ISR(&mux);
#endif
    }
};
}
