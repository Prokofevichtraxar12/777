#include "txpower.h"

#if defined(TX_POWER) && defined(TARGET_TX)

#include <atomic>
#include <stdlib.h>
#include "common.h"
#include "crsf_protocol.h"
#include "handset.h"
#if defined(Regulatory_Domain_EU_CE_2400)
#include "LBT.h"
#endif
#include "POWERMGNT.h"
#include "logging.h"

txpower_config_t txPowerConfig;

static uint32_t lastUpdateMs;
// The UI and RF loop can read the selected policy on different cores.
static std::atomic<uint32_t> lastPos{0};
static PowerLevels_e levels[TXPOWER_MAX_POSITIONS];

static txpower_config_t parseConfig()
{
    const char configStr[] = {TX_POWER, 0};
    char *end;
    const long channel = strtol(configStr, &end, 10);
    if (channel < 1 || channel > CRSF_NUM_CHANNELS || *end != ',')
        return {};
#if defined(ZARNITSA_SLOW_LINK)
    if (channel <= 5) // sticks and ARM are not power switches
        return {};
#endif

    txpower_config_t result = {};
    while (*end == ',' && result.posCount < TXPOWER_MAX_POSITIONS)
    {
        const char *field = end + 1;
        const long mw = strtol(field, &end, 10);
        if (end == field || (*end && *end != ',') || mw < -INT16_MAX || mw > INT16_MAX)
            return {};
        if (mw == 0)
            break;
        result.powerMw[result.posCount++] = int16_t(mw);
    }
    if (result.posCount >= 2)
        result.channel = uint8_t(channel);
    return result;
}

static PowerLevels_e mwToLevel(int32_t mw)
{
    static const int32_t table[PWR_COUNT] = {10, 25, 50, 100, 250, 500, 1000, 2000};
    PowerLevels_e best = PWR_10mW;
    for (int i = 0; i < PWR_COUNT; i++)
    {
        // Preserve nearest-level selection for fixed power. A dynamic
        // ceiling must never round up to the next supported level.
        if (mw < 0 ? table[i] <= -mw : labs(mw - table[i]) < labs(mw - table[best]))
        {
            best = (PowerLevels_e)i;
        }
    }
    return constrain(best, POWERMGNT::getMinPower(), POWERMGNT::getMaxPower());
}

void TxPower_Init()
{
    lastPos = 0;
    lastUpdateMs = 0;
    txPowerConfig = parseConfig();
    for (unsigned i = 0; i < txPowerConfig.posCount; ++i)
        levels[i] = mwToLevel(txPowerConfig.powerMw[i]);
    DBGLN("TX_POWER ch=%u pos=%u", txPowerConfig.channel, txPowerConfig.posCount);
}

uint8_t TxPower_Level(uint8_t fallback)
{
    const uint32_t pos = lastPos;
    return pos ? uint8_t(levels[pos - 1]) : fallback;
}

bool TxPower_Dynamic(bool fallback)
{
    const uint32_t pos = lastPos;
    return pos ? txPowerConfig.powerMw[pos - 1] < 0 : fallback;
}

void TxPower_Update(uint32_t now)
{
    if (!txPowerConfig.channel || now - lastUpdateMs < TXPOWER_UPDATE_MS)
    {
        return;
    }
    lastUpdateMs = now;

    if (!handset || InBindingMode || firmwareOptions.is_airport ||
        (connectionState != connected && connectionState != disconnected))
        return;
#if defined(ZARNITSA_SLOW_LINK)
    uint32_t lastRc;
    const uint32_t val = handset->readChannel(txPowerConfig.channel - 1, lastRc);
    if (!Zarnitsa::handsetReady(lastRc, micros()))
        return;
#else
    const uint32_t lastRc = handset->GetRCdataLastRecv();
    if (!lastRc || uint32_t(micros() - lastRc) > 1000000U)
        return;
    const uint32_t val = ChannelData[txPowerConfig.channel - 1];
#endif
    if (val > CRSF_CHANNEL_VALUE_EXT_MAX)
        return;
    const uint8_t pos = CRSF_to_N(val, txPowerConfig.posCount) + 1;
    if (pos == lastPos)
    {
        return; // apply only on position change; Dynamic Power owns the rest
    }
    lastPos = pos;

    // Never call model setters here: they queue a blocking EEPROM write
    // and radio reconfiguration on every change of the switch.
    const PowerLevels_e level = levels[pos - 1];
#if defined(Regulatory_Domain_EU_CE_2400)
    if (level > PWR_10mW)
    {
        LbtEnableIfRequired();
        if (!LbtIsEnabled)
        {
            lastPos = 0;
            return;
        }
    }
#endif
    POWERMGNT::setPower(level);
#if defined(Regulatory_Domain_EU_CE_2400)
    if (level <= PWR_10mW)
        LbtEnableIfRequired();
#endif
    DBGLN("TX_POWER pos=%u mw=%d", pos, txPowerConfig.powerMw[pos - 1]);
}

#endif // TX_POWER && TARGET_TX
