#include "failsafe.h"

#if defined(FAILSAFE)

#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "crsf_protocol.h"
#include "logging.h"

#if defined(TARGET_RX)

extern uint32_t LastValidPacket; // rx_main.cpp, updated from ISR
extern void crsfRCFrameAvailable();

failsafe_config_t failsafeConfig;

#define FAILSAFE_INJECT_INTERVAL_MS 20

static uint32_t snapshot[16];       // last live channel values
static uint32_t lossStartMs;        // when the silence began
static uint32_t lastInjectMs;
static bool     holding;            // stage 1/2 currently driving the output

static void parseConfig()
{
    const char configStr[] = {FAILSAFE, 0};
    char buf[64];
    strlcpy(buf, configStr, sizeof(buf));

    long values[10] = {0};
    char *tok = strtok(buf, ",");
    for (int i = 0; i < 10 && tok != nullptr; i++)
    {
        values[i] = atol(tok);
        tok = strtok(nullptr, ",");
    }

    failsafeConfig.channel = (uint8_t)values[0];
    failsafeConfig.delayMs = (uint32_t)values[1];
    for (int i = 0; i < FAILSAFE_MAX_OVERRIDES; i++)
    {
        failsafeConfig.ovrChannel[i] = (uint8_t)values[2 + i * 2];
        failsafeConfig.ovrValue[i] = (int16_t)values[3 + i * 2];
    }
}

void Failsafe_Init()
{
    parseConfig();
    holding = false;
    DBGLN("FAILSAFE ch=%u delay=%lu", failsafeConfig.channel,
          (unsigned long)failsafeConfig.delayMs);
}

typedef enum { fsPosLow, fsPosMid, fsPosHigh } fsPos_e;

static fsPos_e controlPosition()
{
    if (failsafeConfig.channel == 0 || failsafeConfig.channel > 16)
    {
        return fsPosLow;
    }
    const uint32_t val = snapshot[failsafeConfig.channel - 1];
    if (val < 592)  // ~1250us
    {
        return fsPosLow;
    }
    if (val > 1392) // ~1750us
    {
        return fsPosHigh;
    }
    return fsPosMid;
}

static uint32_t overrideValue(int16_t v, uint32_t baseCrsf)
{
    int32_t us;
    if (v >= 988 && v <= 2012)
    {
        us = v; // absolute
    }
    else
    {
        us = (int32_t)CRSF_to_US((uint16_t)baseCrsf) + v; // delta from last value
    }
    if (us < 988) us = 988;
    if (us > 2012) us = 2012;
    return fmap((uint16_t)us, US_CHANNEL_VALUE_STD_MIN, US_CHANNEL_VALUE_STD_MAX,
                CRSF_CHANNEL_VALUE_STD_MIN, CRSF_CHANNEL_VALUE_STD_MAX);
}

static void applyOverrides()
{
    for (int i = 0; i < FAILSAFE_MAX_OVERRIDES; i++)
    {
        const uint8_t ch = failsafeConfig.ovrChannel[i];
        if (ch == 0 || ch > 16)
        {
            continue;
        }
        ChannelData[ch - 1] = overrideValue(failsafeConfig.ovrValue[i], snapshot[ch - 1]);
    }
}

static void injectFrame(uint32_t now)
{
    if (now - lastInjectMs < FAILSAFE_INJECT_INTERVAL_MS)
    {
        return;
    }
    lastInjectMs = now;
    crsfRCFrameAvailable();
}

void Failsafe_Update(uint32_t now)
{
    if (failsafeConfig.channel == 0)
    {
        return;
    }

    const uint32_t localLastValidPacket = LastValidPacket; // ISR-updated
    const bool linkAlive = (connectionState == connected)
        && ((int32_t)(now - localLastValidPacket) < (int32_t)FAILSAFE_HOLD_START_MS);

    if (linkAlive)
    {
        memcpy(snapshot, ChannelData, sizeof(snapshot));
        holding = false;
        if (controlPosition() == fsPosHigh)
        {
            // Bench test: force stage 2 values onto the live stream
            applyOverrides();
        }
        return;
    }

    const fsPos_e pos = controlPosition();
    if (pos == fsPosLow)
    {
        holding = false; // failsafe disabled by the switch: stock behaviour
        return;
    }
    if (pos == fsPosHigh)
    {
        lossStartMs = now; // forced: straight to stage 2
    }
    else if (!holding)
    {
        holding = true;
        lossStartMs = now;
    }

    // Stage 1: hold the snapshot. Stage 2: snapshot + overrides.
    memcpy(ChannelData, snapshot, sizeof(snapshot));
    if (pos == fsPosHigh || now - lossStartMs >= failsafeConfig.delayMs)
    {
        applyOverrides();
    }
    injectFrame(now);
}

#endif // TARGET_RX
#endif // FAILSAFE
