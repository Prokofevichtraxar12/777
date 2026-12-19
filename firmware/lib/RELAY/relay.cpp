#include "relay.h"

#if defined(RELAY)

#include <Arduino.h>
#include <stdlib.h>
#include <string.h>
#include "targets.h"
#include "common.h"
#include "crsf_protocol.h"
#include "logging.h"

relay_config_t relayConfig;

#define RELAY_UPDATE_INTERVAL_MS 20

static uint32_t lastUpdateMs;

static void parseConfig()
{
    const char configStr[] = {RELAY, 0};
    char buf[48];
    strlcpy(buf, configStr, sizeof(buf));

    unsigned values[6] = {0};
    char *tok = strtok(buf, ",");
    for (int i = 0; i < 6 && tok != nullptr; i++)
    {
        values[i] = (unsigned)atoi(tok);
        tok = strtok(nullptr, ",");
    }

    relayConfig.button.channel   = (uint8_t)values[0];
    relayConfig.button.posCount  = (uint8_t)(values[1] / 10);
    relayConfig.button.activePos = (uint8_t)(values[1] % 10);
    relayConfig.button.inverted  = (uint8_t)(values[2] != 0);
    relayConfig.led.channel      = (uint8_t)values[3];
    relayConfig.led.posCount     = (uint8_t)(values[4] / 10);
    relayConfig.led.activePos    = (uint8_t)(values[4] % 10);
    relayConfig.led.inverted     = (uint8_t)(values[5] != 0);

    if (relayConfig.button.posCount == 0)
    {
        relayConfig.button.channel = 0;
    }
    if (relayConfig.led.posCount == 0)
    {
        relayConfig.led.channel = 0;
    }
}

static bool outputActive(const relay_output_t *out)
{
    // Absolute RC channel number CH1..CH16 -> ChannelData index 0..15
    const uint32_t val = ChannelData[out->channel - 1];
    uint32_t pos = 1;
    if (val > CRSF_CHANNEL_VALUE_1000)
    {
        pos = 1 + (val - CRSF_CHANNEL_VALUE_1000) * out->posCount /
            (CRSF_CHANNEL_VALUE_2000 - CRSF_CHANNEL_VALUE_1000 + 1);
        if (pos > out->posCount)
        {
            pos = out->posCount;
        }
    }
    bool active = (pos == out->activePos);
    return out->inverted ? !active : active;
}

static void driveOutput(const relay_output_t *out, int pin)
{
    if (out->channel == 0 || pin == UNDEF_PIN)
    {
        return;
    }
    digitalWrite(pin, outputActive(out) ? HIGH : LOW);
}

void Relay_Init()
{
    parseConfig();

    if (relayConfig.led.channel != 0 && GPIO_PIN_LED_RED != UNDEF_PIN)
    {
        pinMode(GPIO_PIN_LED_RED, OUTPUT);
        digitalWrite(GPIO_PIN_LED_RED, LOW);
    }
    if (relayConfig.button.channel != 0 && GPIO_PIN_BUTTON != UNDEF_PIN)
    {
        // The pad is a button by design; RELAY repurposes it as an output,
        // so binding via button is unavailable while btnCh is configured.
        pinMode(GPIO_PIN_BUTTON, OUTPUT);
        digitalWrite(GPIO_PIN_BUTTON, LOW);
    }

    DBGLN("RELAY btnCh=%u ledCh=%u", relayConfig.button.channel, relayConfig.led.channel);
}

bool Relay_OwnsRedLed()
{
    return relayConfig.led.channel != 0 && GPIO_PIN_LED_RED != UNDEF_PIN;
}

bool Relay_OwnsButton()
{
    return relayConfig.button.channel != 0 && GPIO_PIN_BUTTON != UNDEF_PIN;
}

void Relay_Update(uint32_t now)
{
    if (now - lastUpdateMs < RELAY_UPDATE_INTERVAL_MS)
    {
        return;
    }
    lastUpdateMs = now;

    // Button init runs after Relay_Init and sets the pad back to an input.
    if (relayConfig.led.channel != 0 && GPIO_PIN_LED_RED != UNDEF_PIN)
    {
        pinMode(GPIO_PIN_LED_RED, OUTPUT);
    }
    if (relayConfig.button.channel != 0 && GPIO_PIN_BUTTON != UNDEF_PIN)
    {
        pinMode(GPIO_PIN_BUTTON, OUTPUT);
    }
    driveOutput(&relayConfig.led, GPIO_PIN_LED_RED);
    driveOutput(&relayConfig.button, GPIO_PIN_BUTTON);
}

#endif // RELAY
