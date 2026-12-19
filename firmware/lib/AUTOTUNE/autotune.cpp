#include "autotune.h"

#if defined(AUTO_TUNE)

#include <stdlib.h>
#include <string.h>
#include "FHSS.h"
#include "common.h"
#include "logging.h"

autotune_config_t autoTuneConfig;

// Sub-bands inside the configured frequency bounds (the "pool")
static uint32_t poolMask;
// Mask currently installed in the FHSS remap table
static uint32_t activeMask;
static uint8_t activeVersion;   // 4-bit, matches OTA_AutoTune_s.version
static uint8_t lastIssuedVersion;

// Scheduled (not yet applied) mask switch
static volatile bool     pendingValid;
static volatile uint8_t  pendingVersion;
static volatile uint8_t  pendingApplyNonce;
static uint32_t pendingMask;

#if defined(TARGET_RX)
// Per-sub-band link quality, EMA of packet success in percent
static uint8_t  sbLqEma[AUTOTUNE_SUBBANDS];
static uint8_t  sbSamples[AUTOTUNE_SUBBANDS];
static uint32_t lastEvalMs;
static uint32_t lastRecoverMs;
static uint32_t lastSwitchMs;
static uint8_t  burstSendsLeft;
static uint8_t  tlmSlotsSinceSend;
#endif

static uint32_t domainStartHz()
{
#if defined(RADIO_LR1121)
    return FHSSconfig->freq_start;
#else
    return (uint32_t)(FHSSconfig->freq_start * FREQ_STEP);
#endif
}

static uint32_t domainStopHz()
{
#if defined(RADIO_LR1121)
    return FHSSconfig->freq_stop;
#else
    return (uint32_t)(FHSSconfig->freq_stop * FREQ_STEP);
#endif
}

// Sub-band index per channel, precomputed at Init so the ISR paths
// do no division (the table is valid only after AutoTune_Init)
static uint8_t chSubBand[FHSS_SEQUENCE_LEN];

static void buildSubBandTable()
{
    for (uint32_t ch = 0; ch < FHSSconfig->freq_count; ch++)
    {
        chSubBand[ch] = (uint8_t)(ch * AUTOTUNE_SUBBANDS / FHSSconfig->freq_count);
    }
}

static inline uint8_t subBandOfChannel(uint8_t channel)
{
    return chSubBand[channel];
}

static bool subBandInPool(uint8_t subBand)
{
    // Sub-band frequency span within the domain
    const uint32_t start = domainStartHz();
    const uint32_t span = domainStopHz() - start;
    const uint32_t sbStart = start + span * subBand / AUTOTUNE_SUBBANDS;
    const uint32_t sbStop = start + span * (subBand + 1) / AUTOTUNE_SUBBANDS;

    for (int band = 0; band < 2; band++)
    {
        if (autoTuneConfig.freqMax[band] == 0)
        {
            continue;
        }
        const uint32_t bandStart = (uint32_t)autoTuneConfig.freqMin[band] * 1000000UL;
        const uint32_t bandStop = (uint32_t)autoTuneConfig.freqMax[band] * 1000000UL;
        if (sbStart < bandStop && sbStop > bandStart)
        {
            return true;
        }
    }
    return false;
}

void ICACHE_RAM_ATTR AutoTune_BuildChannelMap(uint32_t mask)
{
    const uint32_t freqCount = FHSSconfig->freq_count;

    // The sync channel sub-band must always stay usable, otherwise
    // TX and RX could lose the only rendezvous frequency they share.
    mask |= 1UL << subBandOfChannel(sync_channel);

    uint8_t allowed[256];
    uint32_t allowedCount = 0;
    for (uint32_t ch = 0; ch < freqCount; ch++)
    {
        if (mask & (1UL << subBandOfChannel(ch)))
        {
            allowed[allowedCount++] = ch;
        }
    }
    if (allowedCount == 0)
    {
        allowed[allowedCount++] = sync_channel;
    }

    // Blocked channels are spread deterministically over the allowed ones;
    // both sides compute the same table from the same mask.
    for (uint32_t ch = 0; ch < freqCount; ch++)
    {
        if (mask & (1UL << subBandOfChannel(ch)))
        {
            FHSSchannelRemap[ch] = ch;
        }
        else
        {
            FHSSchannelRemap[ch] = allowed[ch % allowedCount];
        }
    }
    for (uint32_t ch = freqCount; ch < FHSS_SEQUENCE_LEN; ch++)
    {
        FHSSchannelRemap[ch] = ch;
    }

    FHSSremapActive = (mask != AUTOTUNE_MASK_FULL);
    activeMask = mask;
}

void ICACHE_RAM_ATTR AutoTune_MaybeApply(uint8_t nonce)
{
    if (pendingValid && (int8_t)(nonce - pendingApplyNonce) >= 0)
    {
        pendingValid = false;
        activeVersion = pendingVersion;
        AutoTune_BuildChannelMap(pendingMask);
    }
}

static void parseConfig()
{
    // build_flags.py converts -DAUTO_TUNE="ch,f1min,f1max,f2min,f2max"
    // into comma-separated ASCII codes (same scheme as LATEST_COMMIT)
    const char configStr[] = {AUTO_TUNE, 0};
    char buf[48];
    strlcpy(buf, configStr, sizeof(buf));

    unsigned values[5] = {0};
    char *tok = strtok(buf, ",");
    for (int i = 0; i < 5 && tok != nullptr; i++)
    {
        values[i] = (unsigned)atoi(tok);
        tok = strtok(nullptr, ",");
    }

    autoTuneConfig.channel = (uint8_t)values[0];
    autoTuneConfig.freqMin[0] = (uint16_t)values[1];
    autoTuneConfig.freqMax[0] = (uint16_t)values[2];
    autoTuneConfig.freqMin[1] = (uint16_t)values[3];
    autoTuneConfig.freqMax[1] = (uint16_t)values[4];
}

void AutoTune_Init()
{
    parseConfig();
    buildSubBandTable();

    poolMask = 0;
    for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
    {
        if (subBandInPool(sb))
        {
            poolMask |= 1UL << sb;
        }
    }
    if (poolMask == 0)
    {
        // Misconfigured bounds would kill the link; fall back to the domain
        poolMask = AUTOTUNE_MASK_FULL;
    }
    poolMask |= 1UL << subBandOfChannel(sync_channel);

    activeVersion = 0;
    lastIssuedVersion = 0;
    pendingValid = false;
    AutoTune_BuildChannelMap(poolMask);

#if defined(TARGET_RX)
    for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
    {
        sbLqEma[sb] = 100;
        sbSamples[sb] = 0;
    }
#endif

    DBGLN("AUTO_TUNE ch=%u pool=%06lx", autoTuneConfig.channel, (unsigned long)poolMask);
}

#if defined(TARGET_RX)

void ICACHE_RAM_ATTR AutoTune_RxSlot(bool packetReceived)
{
    if (connectionState != connected)
    {
        return; // do not poison sub-band stats while scanning/disconnected
    }
    // Quality is credited to the sub-band of the frequency actually used,
    // i.e. after the remap: blocked sub-bands must not collect samples
    // from slots that were hopped to an allowed frequency.
    const uint8_t seqChannel = FHSSsequence[FHSSgetCurrIndex()];
    const uint8_t channel = FHSSremapActive ? FHSSchannelRemap[seqChannel] : seqChannel;
    const uint8_t sb = subBandOfChannel(channel);
    sbLqEma[sb] = (uint8_t)(((uint16_t)sbLqEma[sb] * 7 + (packetReceived ? 100 : 0)) / 8);
    if (sbSamples[sb] != 0xff)
    {
        sbSamples[sb]++;
    }
}

typedef enum { atModeOff, atModeAuto, atModeForced } atMode_e;

static atMode_e currentMode()
{
    // MILELRS semantics: 0 = feature off, 1..16 = absolute channel CH1..CH16
    // (AUXn = CH(n+4)), >16 = always auto
    if (autoTuneConfig.channel == 0)
    {
        return atModeOff;
    }
    if (autoTuneConfig.channel > 16)
    {
        return atModeAuto;
    }
    const uint32_t chValue = ChannelData[autoTuneConfig.channel - 1];
    if (chValue < 592)  // ~1250us
    {
        return atModeOff;
    }
    if (chValue > 1392) // ~1750us
    {
        return atModeForced;
    }
    return atModeAuto;
}

static uint32_t computeAutoMask()
{
    // Hysteresis: a sub-band is blocked below AUTOTUNE_LQ_BLOCK and only
    // re-admitted above AUTOTUNE_LQ_UNBLOCK, so a channel hovering near the
    // threshold does not flap the whole mask. Blocked sub-bands collect no
    // samples (post-remap accounting), so re-admission happens via the
    // periodic recovery re-probe which resets their EMA to 100.
    uint32_t mask = activeMask;
    for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
    {
        if (!(poolMask & (1UL << sb)))
        {
            mask &= ~(1UL << sb);
        }
        else if ((mask & (1UL << sb))
            && sbSamples[sb] >= AUTOTUNE_MIN_SAMPLES
            && sbLqEma[sb] < AUTOTUNE_LQ_BLOCK)
        {
            mask &= ~(1UL << sb);
        }
        else if (!(mask & (1UL << sb)) && sbLqEma[sb] > AUTOTUNE_LQ_UNBLOCK)
        {
            mask |= 1UL << sb;
        }
    }
    mask |= 1UL << subBandOfChannel(sync_channel);

    // Keep enough sub-bands for hopping diversity: unblock the best ones
    for (int need = AUTOTUNE_MIN_SUBBANDS - __builtin_popcount(mask); need > 0; need--)
    {
        int bestSb = -1;
        for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
        {
            if (!(mask & (1UL << sb)) && (poolMask & (1UL << sb))
                && (bestSb < 0 || sbLqEma[sb] > sbLqEma[bestSb]))
            {
                bestSb = sb;
            }
        }
        if (bestSb < 0)
        {
            break;
        }
        mask |= 1UL << bestSb;
    }
    return mask;
}

static void scheduleMask(uint32_t mask, uint8_t nonceNow)
{
    pendingMask = mask;
    lastIssuedVersion = (lastIssuedVersion + 1) & 0x0f;
    pendingVersion = lastIssuedVersion;
    pendingApplyNonce = nonceNow + AUTOTUNE_APPLY_DELAY;
    pendingValid = true;
    burstSendsLeft = AUTOTUNE_BURST_SENDS;
    tlmSlotsSinceSend = 0;
}

void AutoTune_RxUpdate(uint32_t now)
{
    if (connectionState != connected)
    {
        return;
    }

    if (now - lastRecoverMs > AUTOTUNE_RECOVER_MS)
    {
        lastRecoverMs = now;
        // Optimistic re-probe: blocked sub-bands are re-measured from scratch
        for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
        {
            sbLqEma[sb] = 100;
            sbSamples[sb] = 0;
        }
    }

    if (now - lastEvalMs < AUTOTUNE_EVAL_PERIOD_MS)
    {
        return;
    }
    lastEvalMs = now;

    uint32_t targetMask;
    switch (currentMode())
    {
    case atModeForced:
        targetMask = AUTOTUNE_MASK_FULL;
        break;
    case atModeAuto:
        targetMask = computeAutoMask();
        break;
    default:
        targetMask = poolMask;
        break;
    }

    const uint32_t inEffectMask = pendingValid ? pendingMask : activeMask;
    if (targetMask != inEffectMask && now - lastSwitchMs >= AUTOTUNE_MIN_DWELL_MS)
    {
        lastSwitchMs = now;
        scheduleMask(targetMask, OtaNonce);
    }
}

bool ICACHE_RAM_ATTR AutoTune_RxGetTelemetry(OTA_AutoTune_s *pkt)
{
    if (burstSendsLeft == 0)
    {
        if (tlmSlotsSinceSend < AUTOTUNE_HEARTBEAT_SLOTS)
        {
            tlmSlotsSinceSend++;
            return false;
        }
    }
    else
    {
        burstSendsLeft--;
    }
    tlmSlotsSinceSend = 0;

    const uint32_t reportMask = pendingValid ? pendingMask : activeMask;
    if (pendingValid)
    {
        // Not yet applied: repeat the scheduled switch so the TX catches it
        pkt->version = pendingVersion;
        pkt->applyNonce = pendingApplyNonce;
    }
    else
    {
        // Heartbeat of the active mask; a TX that missed the switch applies it now
        pkt->version = activeVersion;
        pkt->applyNonce = OtaNonce + 8;
    }
    pkt->mask[0] = (uint8_t)(reportMask & 0xff);
    pkt->mask[1] = (uint8_t)((reportMask >> 8) & 0xff);
    pkt->mask[2] = (uint8_t)((reportMask >> 16) & 0xff);
    pkt->reserved = 0;
    // Status for the TX side: how many pool sub-bands are currently blocked
    pkt->free[0] = (uint8_t)__builtin_popcount(poolMask & ~reportMask);
    return true;
}

#endif // TARGET_RX

#if defined(TARGET_TX)

void ICACHE_RAM_ATTR AutoTune_TxReceive(const OTA_AutoTune_s *pkt)
{
    const uint32_t mask = (uint32_t)pkt->mask[0]
        | ((uint32_t)pkt->mask[1] << 8)
        | ((uint32_t)pkt->mask[2] << 16);
    // version is 4 bits and wraps. A wrapped version that carries a new mask
    // must still be applied; an identical mask is ignored.
    if ((pkt->version == activeVersion && mask == activeMask)
        || (pendingValid && pkt->version == pendingVersion && mask == pendingMask))
    {
        return;
    }
    pendingMask = mask;
    pendingVersion = pkt->version;
    pendingApplyNonce = pkt->applyNonce;
    pendingValid = true;
}

#endif // TARGET_TX

#endif // AUTO_TUNE
