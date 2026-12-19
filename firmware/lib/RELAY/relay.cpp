#include "relay.h"

#if defined(RELAY)

#include <stdlib.h>
#include "targets.h"
#include "common.h"
#include "crsf_protocol.h"
#include "logging.h"
#if defined(TARGET_RX) && defined(ZARNITSA_SLOW_LINK)
#include "OTA.h"
#endif

#define RELAY_UPDATE_INTERVAL_MS 20

static uint32_t lastUpdateMs;

static relay_output_t parseOutput(long channel, long position, long mode)
{
    // Validate before narrowing: a malformed channel must not index past
    // ChannelData or wrap around and claim a pad.
    if (channel < 1 || channel > CRSF_NUM_CHANNELS || position < 11 || position > 99 ||
        position % 10 == 0 || position % 10 > position / 10 || (mode != 0 && mode != 1))
    {
        return {};
    }
    return {uint8_t(channel), uint8_t(position / 10), uint8_t(position % 10), uint8_t(mode)};
}

static relay_config_t parseConfig()
{
    const char configStr[] = {RELAY, 0};
    const char *field = configStr;
    long values[6];
    for (unsigned i = 0; i < 6; ++i)
    {
        char *end;
        values[i] = strtol(field, &end, 10);
        if (field == end || *end != (i < 5 ? ',' : '\0'))
            return {};
        field = end + 1;
    }
    return {parseOutput(values[0], values[1], values[2]),
            parseOutput(values[3], values[4], values[5])};
}

// Parse the immutable flag independently of GPIO setup: LED and button
// initialization must see the same owners as their later event handlers.
const relay_config_t relayConfig = parseConfig();

bool Relay_OwnsPin(int pin)
{
    return pin != UNDEF_PIN &&
           ((relayConfig.led.channel && pin == GPIO_PIN_LED_RED) ||
            (relayConfig.button.channel && pin == GPIO_PIN_BUTTON));
}

static void driveOutput(const relay_output_t *out, int pin, uint32_t now)
{
    if (out->channel == 0 || pin == UNDEF_PIN)
    {
        return;
    }
    const uint32_t val = ChannelData[out->channel - 1];
    bool valid = val <= CRSF_CHANNEL_VALUE_EXT_MAX;
#if defined(TARGET_RX)
    valid = valid && connectionState == connected && !InBindingMode &&
            connectionHasModelMatch && teamraceHasModelMatch;
#if defined(ZARNITSA_SLOW_LINK)
    // A long disconnect override or non-RC packets can keep the link up
    // after RC data stops. Resync also clears the channel seen mask.
    const uint8_t sample = out->channel <= 5 ? 0 : out->channel - 5;
    valid = valid && (otaChannelAges.seen & (1U << sample)) &&
            int32_t(now - otaChannelAges.received[0]) <= ExpressLRS_currAirRate_RFperfParams->DisconnectTimeoutMs;
#endif
#endif
    const bool active = valid && CRSF_to_N(val, out->posCount) + 1 == out->activePos;
    digitalWrite(pin, active != bool(out->inverted) ? HIGH : LOW);
}

void Relay_Init()
{
    if (relayConfig.led.channel != 0 && GPIO_PIN_LED_RED != UNDEF_PIN)
    {
        pinMode(GPIO_PIN_LED_RED, OUTPUT);
        digitalWrite(GPIO_PIN_LED_RED, relayConfig.led.inverted ? HIGH : LOW);
    }
    if (relayConfig.button.channel != 0 && GPIO_PIN_BUTTON != UNDEF_PIN)
    {
        // The pad is a button by design; RELAY repurposes it as an output,
        // so binding via button is unavailable while btnCh is configured.
        pinMode(GPIO_PIN_BUTTON, OUTPUT);
        digitalWrite(GPIO_PIN_BUTTON, relayConfig.button.inverted ? HIGH : LOW);
    }

    DBGLN("RELAY btnCh=%u ledCh=%u", relayConfig.button.channel, relayConfig.led.channel);
}

void Relay_Update(uint32_t now)
{
    if (now - lastUpdateMs < RELAY_UPDATE_INTERVAL_MS)
    {
        return;
    }
    lastUpdateMs = now;

    driveOutput(&relayConfig.led, GPIO_PIN_LED_RED, now);
    driveOutput(&relayConfig.button, GPIO_PIN_BUTTON, now);
}

#endif // RELAY
