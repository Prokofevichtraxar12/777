#include "autotune.h"

#if defined(AUTO_TUNE)

#include <stdlib.h>
#include <string.h>
#include "device.h"
#include "FHSS.h"
#include "device.h" // PlatformIO does not discover this through include/common.h
#include "common.h"
#include "logging.h"
#if defined(TARGET_NATIVE)
#include "SX1280_Regs.h"
#endif

autotune_config_t autoTuneConfig;

// Sub-bands inside the configured frequency bounds (the "pool")
static uint32_t poolMask;
// Mask currently installed in the FHSS remap table
static volatile uint32_t activeMask;
static uint8_t activeVersion;   // 4-bit, matches OTA_AutoTune_s.version
static uint32_t syncBit;
static bool entireDomainInPool;
static uint16_t channelCount; // keep hop callbacks independent of flash-resident FHSSconfig

// Only the radio/timer callbacks handle transactions. The RX loop publishes
// a single candidate word, never a partially populated pending transaction.
static OTA_AutoTune_s pending;
static bool pendingValid;
static bool confirmed;
static uint8_t sendsLeft;

#if defined(TARGET_RX)
// Per-sub-band link quality, EMA of packet success in percent
static volatile uint8_t sbLqEma[AUTOTUNE_SUBBANDS];
static volatile uint8_t sbSamples[AUTOTUNE_SUBBANDS];
#if defined(ZARNITSA_SLOW_LINK)
static volatile int8_t noiseDbm[AUTOTUNE_SUBBANDS];
static volatile uint8_t noiseSamples[AUTOTUNE_SUBBANDS];
#endif
static volatile uint32_t candidate;
static volatile uint32_t lastSwitchMs;
static volatile uint32_t probing;
static uint8_t nextProbe;
static uint8_t lastIssuedVersion;
static uint32_t lastEvalMs;
static uint32_t lastRecoverMs;
static uint8_t  tlmSlotsSinceSend;
#elif defined(TARGET_TX)
static uint8_t lastConfirmationNonce;
#endif

static uint32_t channelHz(uint32_t ch)
{
    const uint32_t reg = FHSSconfig->freq_start + ch * freq_spread / FREQ_SPREAD_SCALE;
#if defined(RADIO_LR1121)
    return reg;
#else
    return (uint32_t)(reg * FREQ_STEP);
#endif
}

static uint8_t chSubBand[FHSS_SEQUENCE_LEN];
static bool inPool[FHSS_SEQUENCE_LEN];

static void buildSubBandTable()
{
    poolMask = 0;
    channelCount = FHSSconfig->freq_count;
    entireDomainInPool = true;
    for (uint32_t ch = 0; ch < channelCount; ch++)
    {
        chSubBand[ch] = (uint8_t)(ch * AUTOTUNE_SUBBANDS / channelCount);
        // Test the actual channel centre, not an overlapping sub-band.
        const uint32_t hz = channelHz(ch);
        inPool[ch] = ch == sync_channel;
        for (unsigned band = 0; band < 2; ++band)
        {
            if (hz >= autoTuneConfig.freqMin[band] * 1000000UL &&
                hz <= autoTuneConfig.freqMax[band] * 1000000UL)
            {
                inPool[ch] = true;
            }
        }
        if (inPool[ch])
        {
            poolMask |= 1UL << chSubBand[ch];
        }
        else
        {
            entireDomainInPool = false;
        }
    }
    syncBit = 1UL << chSubBand[sync_channel];
    if (__builtin_popcount(poolMask) < AUTOTUNE_MIN_SUBBANDS)
    {
        // Invalid manual configuration: never collapse hopping onto sync.
        entireDomainInPool = true;
        for (uint32_t ch = 0; ch < channelCount; ++ch)
        {
            inPool[ch] = true;
            poolMask |= 1UL << chSubBand[ch];
        }
    }
}

static void ICACHE_RAM_ATTR installMap(uint32_t mask)
{
    FHSSremapActive = mask != AUTOTUNE_FORCE_DOMAIN && (!entireDomainInPool || mask != poolMask);
    if (FHSSremapActive)
    {
        uint8_t allowed[FHSS_SEQUENCE_LEN];
        unsigned allowedCount = 0;
        for (unsigned ch = 0; ch < channelCount; ++ch)
        {
            if (inPool[ch] && (mask & (1UL << chSubBand[ch])))
            {
                allowed[allowedCount++] = ch;
            }
        }
        // Round-robin over excluded channels only: even distribution without
        // a division per channel in the hop interrupt. Sync is always allowed.
        unsigned next = 0;
        for (unsigned ch = 0; ch < channelCount; ++ch)
        {
            if (inPool[ch] && (mask & (1UL << chSubBand[ch])))
                FHSSchannelRemap[ch] = ch;
            else
            {
                FHSSchannelRemap[ch] = allowed[next];
                if (++next == allowedCount)
                    next = 0;
            }
        }
    }
    activeMask = mask;
}

static uint32_t ICACHE_RAM_ATTR packetMask(const OTA_AutoTune_s &pkt)
{
    return pkt.fullDomain ? AUTOTUNE_FORCE_DOMAIN :
        (uint32_t)pkt.mask[0] | ((uint32_t)pkt.mask[1] << 8) | ((uint32_t)pkt.mask[2] << 16);
}

void ICACHE_RAM_ATTR AutoTune_ResetLink()
{
    pendingValid = false;
    confirmed = false;
#if defined(TARGET_RX)
    candidate = 0;
    probing = 0;
    tlmSlotsSinceSend = 0;
    sendsLeft = AUTOTUNE_BURST_SENDS;
    lastSwitchMs = millis();
    for (unsigned sb = 0; sb < AUTOTUNE_SUBBANDS; ++sb)
    {
        sbLqEma[sb] = 100;
        sbSamples[sb] = 0;
#if defined(ZARNITSA_SLOW_LINK)
        noiseSamples[sb] = 0;
#endif
    }
#else
    sendsLeft = 0;
#endif
}

void ICACHE_RAM_ATTR AutoTune_MaybeApply(uint8_t nonce)
{
    if (!pendingValid || (int8_t)(nonce - pending.applyNonce) < 0)
        return;

    pendingValid = false;
    if (confirmed)
    {
        activeVersion = pending.version;
        const uint32_t mask = packetMask(pending);
#if defined(TARGET_RX)
        // Re-measure only the returning bands. Don't erase healthy history.
        const uint32_t added = activeMask == AUTOTUNE_FORCE_DOMAIN ? 0 : mask & ~activeMask & poolMask;
        for (unsigned sb = 0; sb < AUTOTUNE_SUBBANDS; ++sb)
        {
            if (added & (1UL << sb))
            {
                sbSamples[sb] = 0;
                sbLqEma[sb] = 100;
#if defined(ZARNITSA_SLOW_LINK)
                noiseSamples[sb] = 0;
#endif
            }
        }
        probing = (probing & mask) | added;
#endif
        installMap(mask);
    }
#if defined(TARGET_RX)
    // Also report the old map if every confirmation was lost.
    sendsLeft = AUTOTUNE_BURST_SENDS;
    lastSwitchMs = millis();
    candidate = 0;
#endif
}

static void parseConfig()
{
    // build_flags.py converts -DAUTO_TUNE="ch,f1min,f1max,f2min,f2max"
    // into comma-separated ASCII codes (same scheme as LATEST_COMMIT)
    char buf[] = {AUTO_TUNE, 0};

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

    activeVersion = 0;
    installMap(poolMask);
    AutoTune_ResetLink();
#if defined(TARGET_RX)
    lastIssuedVersion = 0;
    lastEvalMs = lastRecoverMs = millis();
    nextProbe = 0;
#endif

    DBGLN("AUTO_TUNE ch=%u pool=%06lx", autoTuneConfig.channel, (unsigned long)poolMask);
}

#if defined(TARGET_RX)

void ICACHE_RAM_ATTR AutoTune_RxSlot(bool packetReceived, bool telemetrySlot)
{
    if (telemetrySlot || connectionState != connected || !FHSSusePrimaryFreqBand || FHSSuseDualBand)
    {
        return; // do not poison sub-band stats while scanning/disconnected
    }
    // Quality is credited to the sub-band of the frequency actually used,
    // i.e. after the remap: blocked sub-bands must not collect samples
    // from slots that were hopped to an allowed frequency.
    const uint8_t seqChannel = FHSSsequence[FHSSgetCurrIndex()];
    const uint8_t sb = chSubBand[FHSSmapChannel(seqChannel)];
    sbLqEma[sb] = (uint8_t)(((uint16_t)sbLqEma[sb] * 7 + (packetReceived ? 100 : 0) + 4) / 8);
    if (sbSamples[sb] != 0xff)
    {
        sbSamples[sb]++;
    }
}

#if defined(ZARNITSA_SLOW_LINK)
void ICACHE_RAM_ATTR AutoTune_RxNoise(int8_t dbm)
{
    if (dbm >= 0 || dbm <= -127 || connectionState != connected || InBindingMode ||
        !FHSSusePrimaryFreqBand || FHSSuseDualBand)
        return;
    const uint8_t sb = chSubBand[FHSSmapChannel(FHSSsequence[FHSSgetCurrIndex()])];
    const uint8_t count = noiseSamples[sb];
    noiseDbm[sb] = count ? (3 * noiseDbm[sb] + dbm - 2) / 4 : dbm;
    if (count < 255)
        noiseSamples[sb] = count + 1;
}
#endif

typedef enum { atModeOff, atModeAuto, atModeForced } atMode_e;

static atMode_e currentMode()
{
    if (autoTuneConfig.channel == 0)
    {
        return atModeOff;
    }
    if (autoTuneConfig.channel > 16)
    {
        return atModeAuto;
    }
    const uint32_t chValue = ChannelData[autoTuneConfig.channel - 1];
    if (chValue == CRSF_CHANNEL_VALUE_UNSET || chValue < 592)  // ~1250us
    {
        return atModeOff;
    }
    if (chValue > 1392) // ~1750us
    {
        return atModeForced;
    }
    return atModeAuto;
}

static uint32_t computeAutoMask(uint32_t now)
{
    uint32_t mask = activeMask;
    if (mask == AUTOTUNE_FORCE_DOMAIN)
        mask = poolMask;

    // Uniform loss is not evidence against a particular frequency. Require
    // at least one measured healthy band before removing the worst one.
    int worst = -1;
    bool healthy = false;
#if defined(ZARNITSA_SLOW_LINK)
    int quiet = 0;
    int loudest = -128;
    int noisy = -1;
    for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; ++sb)
    {
        if ((mask & (1UL << sb)) && sbSamples[sb] >= AUTOTUNE_MIN_SAMPLES &&
            sbLqEma[sb] >= AUTOTUNE_LQ_UNBLOCK && noiseSamples[sb] >= AUTOTUNE_MIN_SAMPLES &&
            noiseDbm[sb] < quiet)
            quiet = noiseDbm[sb];
    }
#endif
    for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
    {
        const uint32_t bit = 1UL << sb;
        if (!(mask & bit) || sbSamples[sb] < AUTOTUNE_MIN_SAMPLES)
            continue;
        const uint8_t lq = sbLqEma[sb];
#if defined(ZARNITSA_SLOW_LINK)
        // Compare against a working measured reference. Never prefer a
        // frequency on RSSI alone if every band loses packets.
        const int noise = noiseDbm[sb];
        if (bit != syncBit && noiseSamples[sb] >= AUTOTUNE_MIN_SAMPLES &&
            noise > -90 && noise >= quiet + ((probing & bit) ? 8 : 14))
        {
            if (noise > loudest)
            {
                noisy = sb;
                loudest = noise;
            }
            if (lq >= AUTOTUNE_LQ_UNBLOCK)
                continue;
        }
#endif
        if (lq >= AUTOTUNE_LQ_UNBLOCK)
        {
            healthy = true;
            probing &= ~bit;
        }
        else if (bit != syncBit && (lq < AUTOTUNE_LQ_BLOCK || (probing & bit))
                 && (worst < 0 || lq < sbLqEma[worst]))
        {
            worst = sb;
        }
    }
#if defined(ZARNITSA_SLOW_LINK)
    if (worst < 0)
        worst = noisy;
#endif
    if (healthy && worst >= 0 && __builtin_popcount(mask) > AUTOTUNE_MIN_SUBBANDS)
        return mask & ~(1UL << worst);

    if (now - lastRecoverMs >= AUTOTUNE_RECOVER_MS)
    {
        lastRecoverMs = now;
        for (unsigned i = 0; i < AUTOTUNE_SUBBANDS; ++i)
        {
            const uint32_t bit = 1UL << nextProbe;
            nextProbe = (nextProbe + 1) % AUTOTUNE_SUBBANDS;
            if (poolMask & ~mask & bit)
                return mask | bit;
        }
    }
    return mask;
}

void AutoTune_RxUpdate(uint32_t now)
{
    if (connectionState != connected || !connectionHasModelMatch || !teamraceHasModelMatch ||
        !FHSSusePrimaryFreqBand || FHSSuseDualBand || InBindingMode ||
        ExpressLRS_currTlmDenom <= 1 || ExpressLRS_currTlmDenom > AUTOTUNE_MAX_DENOM ||
        (int32_t)(now - lastSwitchMs) < AUTOTUNE_MIN_DWELL_MS)
    {
        candidate = 0;
        return;
    }
    if (now - lastEvalMs < AUTOTUNE_EVAL_PERIOD_MS || candidate)
        return;
    lastEvalMs = now;

    uint32_t targetMask;
    switch (currentMode())
    {
    case atModeForced:
        targetMask = entireDomainInPool ? poolMask : AUTOTUNE_FORCE_DOMAIN;
        break;
    case atModeAuto:
        targetMask = computeAutoMask(now);
        break;
    default:
        targetMask = poolMask;
        break;
    }

    if (targetMask != activeMask)
        candidate = targetMask;
}

static void ICACHE_RAM_ATTR fillPacket(OTA_AutoTune_s &pkt, uint32_t mask, AutoTuneKind kind,
                                       uint8_t version, uint8_t delay)
{
    pkt.kind = kind;
    pkt.version = version;
    pkt.applyNonce = OtaNonce + delay;
    pkt.fullDomain = mask == AUTOTUNE_FORCE_DOMAIN;
    if (pkt.fullDomain)
        mask = AUTOTUNE_MASK_FULL;
    pkt.mask[0] = mask;
    pkt.mask[1] = mask >> 8;
    pkt.mask[2] = mask >> 16;
    pkt.blocked = __builtin_popcount(poolMask & ~mask);
}

bool ICACHE_RAM_ATTR AutoTune_RxGetTelemetry(OTA_AutoTune_s *pkt)
{
    const uint8_t denom = ExpressLRS_currTlmDenom;
    if (!autoTuneConfig.channel || denom <= 1 || !connectionHasModelMatch || !teamraceHasModelMatch ||
        !FHSSusePrimaryFreqBand || FHSSuseDualBand || InBindingMode)
        return false;

    // Always leave at least one ordinary LINKSTATS/DATA slot between sends.
    if (tlmSlotsSinceSend < AUTOTUNE_HEARTBEAT_SLOTS)
        ++tlmSlotsSinceSend;
    if (tlmSlotsSinceSend == 1)
        return false;

    const uint32_t target = candidate;
    if (!pendingValid && target && target != activeMask && connectionState == connected &&
        denom <= AUTOTUNE_MAX_DENOM)
    {
        // Start the countdown here, not in loop(): even at 1:16 there are
        // three attempts (slots 0, 32, 64) before the switch at slot 80.
        const uint8_t delay = 2 * denom * (AUTOTUNE_BURST_SENDS - 1) + AUTOTUNE_ACK_WINDOW;
        fillPacket(pending, target, AT_PROPOSE, ++lastIssuedVersion, delay);
        pendingValid = true;
        confirmed = false;
        sendsLeft = AUTOTUNE_BURST_SENDS;
    }

    if (pendingValid && (confirmed || !sendsLeft))
        return false;
    if (!sendsLeft && tlmSlotsSinceSend < AUTOTUNE_HEARTBEAT_SLOTS)
        return false;
    if (sendsLeft)
        --sendsLeft;
    tlmSlotsSinceSend = 0;
    if (pendingValid)
        *pkt = pending;
    else
        fillPacket(*pkt, activeMask, AT_REPORT, activeVersion, 8);
    return true;
}

void ICACHE_RAM_ATTR AutoTune_RxConfirm(const OTA_AutoTune_s *pkt)
{
    if (pendingValid && pkt->kind == AT_CONFIRM && pkt->version == pending.version &&
        pkt->applyNonce == pending.applyNonce && packetMask(*pkt) == packetMask(pending))
        confirmed = true;
}

#endif // TARGET_RX

#if defined(TARGET_TX)

void ICACHE_RAM_ATTR AutoTune_TxReceive(const OTA_AutoTune_s *pkt)
{
    const uint32_t mask = packetMask(*pkt);
    const uint8_t lead = pkt->applyNonce - OtaNonce;
    if (!autoTuneConfig.channel || InBindingMode || !FHSSusePrimaryFreqBand || FHSSuseDualBand ||
        (pkt->kind != AT_REPORT && pkt->kind != AT_PROPOSE) || lead == 0 || lead > 127)
        return;
    if (pkt->fullDomain && (pkt->mask[0] != 0xff || pkt->mask[1] != 0xff || pkt->mask[2] != 0xff))
        return;
    if (mask != AUTOTUNE_FORCE_DOMAIN && (!(mask & syncBit) || (mask & ~poolMask) ||
        (mask != poolMask && __builtin_popcount(mask) < AUTOTUNE_MIN_SUBBANDS)))
        return;

    // Four-bit versions wrap. A report with a different map still repairs a
    // missed switch; duplicate reports must not postpone its application.
    if (pendingValid && pending.version == pkt->version && packetMask(pending) == mask &&
        pending.kind == pkt->kind && (pkt->kind == AT_REPORT || pending.applyNonce == pkt->applyNonce))
        return;
    if (pkt->kind == AT_REPORT && mask == activeMask)
    {
        AutoTune_ResetLink();
        activeVersion = pkt->version;
        return;
    }
    pending = *pkt;
    pendingValid = true;
    confirmed = pkt->kind == AT_REPORT;
    sendsLeft = confirmed ? 0 : AUTOTUNE_BURST_SENDS;
}

bool ICACHE_RAM_ATTR AutoTune_TxGetConfirmation(OTA_AutoTune_s *pkt)
{
    if (!pendingValid || !sendsLeft || (int8_t)(pending.applyNonce - OtaNonce) <= 0 ||
        (confirmed && (uint8_t)(OtaNonce - lastConfirmationNonce) < 4))
        return false;
    *pkt = pending;
    pkt->kind = AT_CONFIRM;
    return true;
}

void ICACHE_RAM_ATTR AutoTune_TxConfirmationSent()
{
    confirmed = true;
    lastConfirmationNonce = OtaNonce;
    --sendsLeft;
}

#endif // TARGET_TX

#endif // AUTO_TUNE
