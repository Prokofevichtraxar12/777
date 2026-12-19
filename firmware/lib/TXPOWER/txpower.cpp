#include "txpower.h"

#if defined(TX_POWER)

#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "config.h"
#include "crsf_protocol.h"
#include "POWERMGNT.h"
#include "logging.h"

#if defined(TARGET_TX)

txpower_config_t txPowerConfig;

static uint32_t lastUpdateMs;
static uint8_t  lastPos;

static void parseConfig()
{
    const char configStr[] = {TX_POWER, 0};
    char buf[64];
    strlcpy(buf, configStr, sizeof(buf));

    long values[7] = {0};
    char *tok = strtok(buf, ",");
    for (int i = 0; i < 7 && tok != nullptr; i++)
    {
        values[i] = atol(tok);
        tok = strtok(nullptr, ",");
    }

    txPowerConfig.channel = (uint8_t)values[0];
    txPowerConfig.posCount = 0;
    for (int i = 0; i < TXPOWER_MAX_POSITIONS; i++)
    {
        txPowerConfig.powerMw[i] = (int16_t)values[1 + i];
        if (values[1 + i] != 0 && txPowerConfig.posCount == i)
        {
            txPowerConfig.posCount++;
        }
    }
    if (txPowerConfig.posCount < 2)
    {
        txPowerConfig.channel = 0; // need at least two positions
    }
}

void TxPower_Init()
{
    parseConfig();
    lastPos = 0;
    DBGLN("TX_POWER ch=%u pos=%u", txPowerConfig.channel, txPowerConfig.posCount);
}

static PowerLevels_e mwToLevel(int32_t mw)
{
    static const int32_t table[PWR_COUNT] = {10, 25, 50, 100, 250, 500, 1000, 2000};
    PowerLevels_e best = PWR_10mW;
    for (int i = 0; i < PWR_COUNT; i++)
    {
        if (labs(mw - table[i]) < labs(mw - table[best]))
        {
            best = (PowerLevels_e)i;
        }
    }
    return best;
}

void TxPower_Update(uint32_t now)
{
    if (txPowerConfig.channel == 0 || txPowerConfig.channel > 16)
    {
        return;
    }
    if (now - lastUpdateMs < TXPOWER_UPDATE_MS)
    {
        return;
    }
    lastUpdateMs = now;

    const uint32_t val = ChannelData[txPowerConfig.channel - 1];
    uint32_t pos = 1;
    if (val > CRSF_CHANNEL_VALUE_1000)
    {
        pos = 1 + (val - CRSF_CHANNEL_VALUE_1000) * txPowerConfig.posCount /
            (CRSF_CHANNEL_VALUE_2000 - CRSF_CHANNEL_VALUE_1000 + 1);
        if (pos > txPowerConfig.posCount)
        {
            pos = txPowerConfig.posCount;
        }
    }
    if (pos == lastPos)
    {
        return;
    }
    lastPos = pos;

    const int16_t mw = txPowerConfig.powerMw[pos - 1];
    const PowerLevels_e level = mwToLevel(mw < 0 ? -mw : mw);
    // The dynamic-power ceiling is config.GetPower(), not the last setPower().
    // A positive value is fixed. A negative value is that ceiling with
    // dynamic power enabled. Hardware max (250 mW on the TX12) still clamps it.
    config.SetDynamicPower(mw < 0);
    config.SetPower(level);
    POWERMGNT::setPower(level);
    DBGLN("TX_POWER pos=%u mw=%d", pos, mw);
}

#endif // TARGET_TX
#endif // TX_POWER
