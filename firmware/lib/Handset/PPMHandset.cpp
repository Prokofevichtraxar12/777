#include "targets.h"

#if defined(PLATFORM_ESP32) && defined(TARGET_TX)

#include "PPMHandset.h"
#include "OTA.h"
#include "crsf_protocol.h"
#include "logging.h"

#include <driver/rmt.h>

constexpr auto RMT_TICKS_PER_US = 4;

void PPMHandset::Begin()
{
    constexpr auto divisor = 80 / RMT_TICKS_PER_US;

    rmt_config_t rmt_rx_config = RMT_DEFAULT_CONFIG_RX(static_cast<gpio_num_t>(GPIO_PIN_RCSIGNAL_RX), PPM_RMT_CHANNEL);
    rmt_rx_config.clk_div = divisor;
    rmt_rx_config.rx_config.idle_threshold = min(65000, RMT_TICKS_PER_US * 4000); // greater than 4ms triggers end of frame
    rmt_config(&rmt_rx_config);
    rmt_driver_install(PPM_RMT_CHANNEL, 1000, 0);

    rmt_get_ringbuf_handle(PPM_RMT_CHANNEL, &rb);
    rmt_rx_start(PPM_RMT_CHANNEL, true);
    controllerConnected = false;

#if !defined(ZARNITSA_SLOW_LINK)
    if (connected)
    {
        connected();
    }
#endif
}

void PPMHandset::End()
{
    rmt_driver_uninstall(PPM_RMT_CHANNEL);
}

void PPMHandset::handleInput()
{
    const uint32_t now = millis();
    size_t length = 0;
    uint32_t localChannelData[CRSF_NUM_CHANNELS];

    auto *items = static_cast<rmt_item32_t *>(xRingbufferReceive(rb, &length, 0));
    if (items)
    {
        length /= sizeof(*items);
        size_t channelCount = 0;
        for (size_t i = 0; i < length && i < CRSF_NUM_CHANNELS; i++)
        {
            const auto item = items[i];
            // Stop if there is a 0 duration
            if (item.duration0 == 0 || item.duration1 == 0)
            {
                break;
            }
            channelCount++;
            const auto ppm = (item.duration0 + item.duration1) / RMT_TICKS_PER_US;
            localChannelData[i] = fmap(constrain(ppm, US_CHANNEL_VALUE_STD_MIN, US_CHANNEL_VALUE_STD_MAX),
                                       US_CHANNEL_VALUE_STD_MIN, US_CHANNEL_VALUE_STD_MAX,
                                       CRSF_CHANNEL_VALUE_STD_MIN, CRSF_CHANNEL_VALUE_STD_MAX);
        }
        vRingbufferReturnItem(rb, static_cast<void *>(items));
#if defined(ZARNITSA_SLOW_LINK) && defined(ZN_SNAPSHOT)
        // Reject short input before changing ARM or refreshing the watchdog.
        // Even Wide can switch to Snapshot before another PPM frame arrives.
        constexpr size_t minimumChannels = 12;
#elif defined(ZARNITSA_SLOW_LINK)
        constexpr size_t minimumChannels = 5; // Require an explicit ARM channel.
#else
        constexpr size_t minimumChannels = 1;
#endif
        if (channelCount >= minimumChannels)
        {
            lastPPM = now;
            PerformChannelOverrides(localChannelData, channelCount);
            isArmed = channelCount < 5 || CRSF_to_BIT(localChannelData[AUX1]);
            RCDataReceived(localChannelData, channelCount, isArmed);
            if (!controllerConnected)
            {
                controllerConnected = true;
#if defined(ZARNITSA_SLOW_LINK)
                // Resume RF only after migration and a fresh frame, including after loss.
                if (connected)
                    connected();
#endif
            }
        }
    }
    // Zero is a valid millis() timestamp at startup and on rollover.
    if (controllerConnected && now - lastPPM > 1000U)
    {
        DBGLN("PPM signal lost, disarming");
        controllerConnected = false;
        isArmed = false;
        if (disconnected)
        {
            disconnected();
        }
    }
}

#endif