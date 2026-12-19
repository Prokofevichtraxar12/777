#include "autotune.h"

#if defined(AUTO_TUNE)

#include <stdlib.h>
#include <string.h>
#include "FHSS.h"
#include "device.h" // PlatformIO does not discover this through include/common.h
#include "common.h"
#include "logging.h"
#if defined(TARGET_NATIVE)
#include "SX1280_Regs.h"
#elif defined(ZARNITSA_SLOW_LINK) && !defined(CUSTOM_FREQ2)
#include "options.h"
#endif

autotune_config_t autoTuneConfig;

#if defined(ZARNITSA_SLOW_LINK) && !defined(CUSTOM_FREQ2)
bool FHSStelemetryBaseActive;
uint8_t FHSStelemetryChannel[FHSS_SEQUENCE_LEN];
#endif

// Sub-bands inside the configured frequency bounds (the "pool")
static uint32_t poolMask;
// Mask currently installed in the FHSS remap table
static volatile uint32_t activeMask;
static uint8_t activeVersion;   // 4-bit, matches OTA_AutoTune_s.version
static uint32_t syncBit;
static uint32_t preferredPlan; // healthy AUTO: base frequencies inside the pool
static uint16_t channelCount; // keep hop callbacks independent of flash-resident FHSSconfig

// Only the radio/timer callbacks handle transactions. The RX loop publishes
// a single candidate word, never a partially populated pending transaction.
static OTA_AutoTune_s pending;
static bool pendingValid;
static bool confirmed;
static uint8_t sendsLeft;

#if defined(TARGET_RX)
typedef enum { atModeOff, atModeAuto, atModeForced, atModeUnset } atMode_e;
static volatile atMode_e candidateMode;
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
#if defined(ZARNITSA_SLOW_LINK)
static OTA_AutoTune_s lastReport;
static uint32_t lastReportMs;
static bool haveReport;
#if defined(PLATFORM_ESP32)
static portMUX_TYPE reportMux = portMUX_INITIALIZER_UNLOCKED;
#endif
#endif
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
static bool inBase[FHSS_SEQUENCE_LEN];

void ICACHE_RAM_ATTR AutoTune_SequenceChanged();

static void buildSubBandTable(uint16_t low = 0, uint16_t high = 0)
{
    poolMask = 0;
    channelCount = FHSSconfig->freq_count;
    uint32_t baseMask = 0;
    for (uint32_t ch = 0; ch < channelCount; ch++)
    {
        chSubBand[ch] = (uint8_t)(ch * AUTOTUNE_SUBBANDS / channelCount);
        // Test the actual channel centre, not an overlapping sub-band.
        const uint32_t hz = channelHz(ch);
        inBase[ch] = ch == sync_channel || (hz >= low * 1000000UL && hz <= high * 1000000UL);
        if (inBase[ch])
            baseMask |= 1UL << chSubBand[ch];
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
    }
    syncBit = 1UL << chSubBand[sync_channel];
    if (__builtin_popcount(poolMask) < AUTOTUNE_MIN_SUBBANDS)
    {
        // Invalid manual configuration: never collapse hopping onto sync.
        for (uint32_t ch = 0; ch < channelCount; ++ch)
        {
            inPool[ch] = true;
            poolMask |= 1UL << chSubBand[ch];
        }
    }
    const bool useBase = __builtin_popcount(baseMask) >= AUTOTUNE_MIN_SUBBANDS;
    uint32_t overlap = 0;
    for (unsigned ch = 0; ch < channelCount; ++ch)
    {
        if (!useBase)
            inBase[ch] = true; // no CUSTOM_FREQ: low uses the stock grid
        if (inBase[ch] && inPool[ch])
            overlap |= 1UL << chSubBand[ch];
    }
    preferredPlan = useBase && __builtin_popcount(overlap) >= AUTOTUNE_MIN_SUBBANDS
                  ? AUTOTUNE_BASE | overlap : poolMask;
#if defined(ZARNITSA_SLOW_LINK) && !defined(CUSTOM_FREQ2)
    FHSStelemetryBaseActive = useBase;
    if (useBase)
    {
        // Round-robin over base channels, indexed by logical channel: even
        // spread with no division in the hop ISR, and identical on both
        // sides because it derives from the shared radio profile.
        uint8_t baseList[FHSS_SEQUENCE_LEN];
        unsigned baseCount = 0;
        for (unsigned ch = 0; ch < channelCount; ++ch)
        {
            if (inBase[ch])
                baseList[baseCount++] = ch;
        }
        for (unsigned ch = 0; ch < channelCount; ++ch)
            FHSStelemetryChannel[ch] = baseList[ch % baseCount];
    }
#endif
#if !defined(CUSTOM_FREQ2)
    AutoTune_SequenceChanged();
#endif
}

#if !defined(CUSTOM_FREQ2)
void ICACHE_RAM_ATTR AutoTune_SequenceChanged()
{
    // Pick one original hop per eligible bin in the shared seeded sequence.
    // Alternate halves to spread probes, including on the expanded slow grid.
    memset(FHSSprobeSlot, 0, sizeof(FHSSprobeSlot));
    uint32_t seen = syncBit; // the rendezvous bin is never excluded
    for (unsigned i = 0; i < primaryBandCount; ++i)
    {
        const uint8_t ch = FHSSsequence[i];
        const uint8_t sb = chSubBand[ch];
        if (inPool[ch] && !(seen & (1UL << sb)) && (i >= primaryBandCount / 2U) == bool(sb & 1))
        {
            FHSSprobeSlot[i] = true;
            seen |= 1UL << sb;
        }
    }
}

#else
// Single radio: one plan per position, indexed by the shared FHSS pointer.
// Rebuild only on sequence changes. Neither missed frames nor SYNC advance a
// local band counter. Keep SYNC at its original frequency in every plan.
static constexpr uint16_t secondBand[] = {CUSTOM_FREQ2};
static constexpr unsigned bandChannel = secondBand[3] / 10;
static uint8_t switchPlans[3][FHSS_SEQUENCE_LEN];

static void ICACHE_RAM_ATTR buildSwitchPlans()
{
    uint8_t centres[2][FHSS_SEQUENCE_LEN / 2];
    unsigned count[2] = {};
    for (unsigned i = 0; i < primaryBandCount / 2U; ++i)
    {
        const uint8_t ch = FHSSsequence[i];
        if (ch == sync_channel || !inPool[ch])
            continue;
        const unsigned band = inBase[ch] ? 0 : 1;
        centres[band][count[band]++] = ch;
    }
    // Independent cursors avoid division in the session transition ISR.
    unsigned locked[2] = {}, alternating[2] = {}, next = 0;
    for (unsigned i = 0; i < primaryBandCount; ++i)
    {
        if (FHSSsequence[i] == sync_channel || !count[0] || !count[1])
        {
            for (auto &plan : switchPlans)
                plan[i] = FHSSsequence[i];
            continue;
        }
        for (unsigned band = 0; band < 2; ++band)
        {
            switchPlans[2 * band][i] = centres[band][locked[band]];
            if (++locked[band] == count[band])
                locked[band] = 0;
        }
        switchPlans[1][i] = centres[next][alternating[next]];
        if (++alternating[next] == count[next])
            alternating[next] = 0;
        next ^= 1;
    }
}

static void ICACHE_RAM_ATTR installMap(uint32_t mask)
{
    const unsigned plan = mask == AUTOTUNE_BASE ? 0 : mask == poolMask ? 1 : 2;
    FHSSremapActive = FHSSprobeActive = false;
    memcpy(FHSSchannelRemap, switchPlans[plan], primaryBandCount);
    activeMask = mask;
}

void ICACHE_RAM_ATTR AutoTune_SequenceChanged()
{
    buildSwitchPlans();
    installMap(activeMask);
}
#endif

#if !defined(CUSTOM_FREQ2)
static inline bool ICACHE_RAM_ATTR allowedChannel(uint32_t mask, unsigned ch)
{
    if (mask == AUTOTUNE_BASE)
        return inBase[ch];
    return inPool[ch] && (!(mask & AUTOTUNE_BASE) || inBase[ch]) && (mask & (1UL << chSubBand[ch]));
}

static void ICACHE_RAM_ATTR installMap(uint32_t mask)
{
    FHSSprobeActive = mask != AUTOTUNE_BASE && mask != poolMask;
    uint8_t allowed[FHSS_SEQUENCE_LEN];
    unsigned allowedCount = 0;
    for (unsigned ch = 0; ch < channelCount; ++ch)
    {
        if (allowedChannel(mask, ch))
            allowed[allowedCount++] = ch;
    }
    FHSSremapActive = allowedCount != channelCount;
    if (FHSSremapActive)
    {
        // Round-robin over excluded channels only: even distribution without
        // a division per channel in the hop interrupt. Sync is always allowed.
        unsigned next = 0;
        for (unsigned ch = 0; ch < channelCount; ++ch)
        {
            if (allowedChannel(mask, ch))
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
#endif

static uint32_t ICACHE_RAM_ATTR packetMask(const OTA_AutoTune_s &pkt)
{
    return (pkt.base ? AUTOTUNE_BASE : 0) |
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
#if defined(TARGET_RX) && !defined(CUSTOM_FREQ2)
        // Require fresh probe samples before restoring an excluded band.
        // Preserve the LQ history of working bands and the low EMA of misses.
        const uint32_t added = (activeMask & AUTOTUNE_BASE) ? 0 : mask & ~activeMask & poolMask;
        const uint32_t removed = (activeMask & AUTOTUNE_BASE ? poolMask : activeMask) & ~mask & poolMask;
        for (unsigned sb = 0; sb < AUTOTUNE_SUBBANDS; ++sb)
        {
            if ((added | removed) & (1UL << sb))
            {
                sbSamples[sb] = 0;
                if (added & (1UL << sb))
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
#if defined(CUSTOM_FREQ)
    constexpr uint16_t base[] = {CUSTOM_FREQ};
#else
    constexpr uint16_t base[] = {0, 0};
#endif
    uint16_t values[] = {autoTuneConfig.channel, autoTuneConfig.freqMin[0], autoTuneConfig.freqMax[0],
                         autoTuneConfig.freqMin[1], autoTuneConfig.freqMax[1], base[0], base[1]};
#if defined(ZARNITSA_RADIO_OPTIONS)
    if (ZarnitsaGetRadioOverride(values))
    {
        autoTuneConfig.channel = values[0];
        autoTuneConfig.freqMin[0] = values[1];
        autoTuneConfig.freqMax[0] = values[2];
        autoTuneConfig.freqMin[1] = values[3];
        autoTuneConfig.freqMax[1] = values[4];
    }
#endif
    buildSubBandTable(values[5], values[6]);
#if defined(ZARNITSA_SLOW_LINK)
    // Reject a peer with a different effective grid/plan (including a
    // one-sided Wi-Fi change) before accepting RC even on common SYNC hops.
#if defined(Regulatory_Domain_EU_CE_2400)
    // The web form clips compiled presets to the CE grid. Saving the same
    // effective ranges must not change the tag.
    for (unsigned i = 1; i < 7; i += 2)
    {
        if (values[i] && values[i] < 2400)
            values[i] = 2400;
        if (values[i + 1] > 2480)
            values[i + 1] = 2480;
    }
#endif
    uint16_t profile[] = {Zarnitsa::wireRevision, channelCount, values[0], values[1], values[2], values[3],
                          values[4], values[5], values[6],
#if defined(CUSTOM_FREQ2)
                          secondBand[0], secondBand[1], secondBand[3]
#else
                          0, 0, 0
#endif
    };
    OtaSetRadioProfile(profile, sizeof(profile));
#endif
    activeVersion = 0;
#if defined(CUSTOM_FREQ2)
    activeMask = poolMask;
    AutoTune_SequenceChanged();
#else
    installMap(autoTuneConfig.channel > 16 ? preferredPlan : AUTOTUNE_BASE);
#endif
    AutoTune_ResetLink();
#if defined(TARGET_RX)
    lastIssuedVersion = 0;
    lastEvalMs = lastRecoverMs = millis();
    nextProbe = 0;
#elif defined(TARGET_TX) && defined(ZARNITSA_SLOW_LINK)
    haveReport = false;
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
    const uint8_t channel = FHSSgetCurrChannel();
    if (!inPool[channel])
        return;
    const uint8_t sb = chSubBand[channel];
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
    const uint8_t channel = FHSSgetCurrChannel();
    if (!inPool[channel])
        return;
    const uint8_t sb = chSubBand[channel];
    const uint8_t count = noiseSamples[sb];
    noiseDbm[sb] = count ? (3 * noiseDbm[sb] + dbm - 2) / 4 : dbm;
    if (count < 255)
        noiseSamples[sb] = count + 1;
}
#endif

static atMode_e ICACHE_RAM_ATTR currentMode()
{
#if defined(CUSTOM_FREQ2)
    const unsigned channel = bandChannel ? bandChannel : 17;
#else
    const unsigned channel = autoTuneConfig.channel;
#endif
    if (channel == 0)
    {
        return atModeOff;
    }
    if (channel > 16)
    {
        return atModeAuto;
    }
    const uint32_t chValue = ChannelData[channel - 1];
#if defined(CUSTOM_FREQ2)
    if (chValue == CRSF_CHANNEL_VALUE_UNSET)
        return atModeUnset;
#endif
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

#if !defined(CUSTOM_FREQ2)
static uint32_t computeAutoMask(uint32_t now)
{
    uint32_t mask = activeMask;
    if (mask & AUTOTUNE_BASE)
        mask = poolMask;
    const uint32_t preferred = preferredPlan & AUTOTUNE_MASK_FULL;
    const bool primaryHealthy = (mask & preferred) == preferred;

    // Uniform loss is not evidence against a particular frequency. Require
    // at least one measured healthy band before removing the worst one.
    int worst = -1;
    bool healthy = false;
    uint32_t badReserve = 0;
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
        // While all preferred bins are usable, the others are only probes.
        const bool working = !primaryHealthy || (preferred & bit);
        if (!working && lq < AUTOTUNE_LQ_UNBLOCK)
            badReserve |= bit;
#if defined(ZARNITSA_SLOW_LINK)
        // Compare against a working measured reference. Never prefer a
        // frequency on RSSI alone if every band loses packets.
        const int noise = noiseDbm[sb];
        if (bit != syncBit && noiseSamples[sb] >= AUTOTUNE_MIN_SAMPLES &&
            noise > -90 && noise >= quiet + ((!working || (probing & bit)) ? 8 : 14))
        {
            if (!working)
                badReserve |= bit;
            if (working && noise > loudest)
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
        else if (working && bit != syncBit && (lq < AUTOTUNE_LQ_BLOCK || (probing & bit))
                 && (worst < 0 || lq < sbLqEma[worst]))
        {
            worst = sb;
        }
    }
#if defined(ZARNITSA_SLOW_LINK)
    if (worst < 0)
        worst = noisy;
#endif
    if (healthy && worst >= 0)
    {
        const uint32_t wider = mask & ~badReserve & ~(1UL << worst);
        if (__builtin_popcount(wider) >= AUTOTUNE_MIN_SUBBANDS)
            return wider;
    }

    if (primaryHealthy)
        return preferredPlan;

    if (now - lastRecoverMs >= AUTOTUNE_RECOVER_MS)
    {
        lastRecoverMs = now;
        for (unsigned i = 0; i < AUTOTUNE_SUBBANDS; ++i)
        {
            const uint8_t sb = nextProbe;
            const uint32_t bit = 1UL << sb;
            nextProbe = (nextProbe + 1) % AUTOTUNE_SUBBANDS;
            if (!(poolMask & ~mask & bit) || sbSamples[sb] < AUTOTUNE_MIN_SAMPLES ||
                sbLqEma[sb] < AUTOTUNE_LQ_UNBLOCK)
                continue;
#if defined(ZARNITSA_SLOW_LINK)
            if (noiseSamples[sb] >= AUTOTUNE_MIN_SAMPLES && noiseDbm[sb] > -90 && noiseDbm[sb] >= quiet + 8)
                continue;
#endif
            mask |= bit;
            return (mask & preferred) == preferred ? preferredPlan : mask;
        }
    }
    return mask;
}
#endif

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
    const atMode_e mode = currentMode();
    if (mode != candidateMode)
    {
        // Only withdraw unsent proposals. An on-air transaction has a
        // shared deadline and must finish on both ends, even after a toggle.
        candidate = 0;
        candidateMode = mode;
    }
    else if (now - lastEvalMs < AUTOTUNE_EVAL_PERIOD_MS || candidate)
        return;
    lastEvalMs = now;

    uint32_t targetMask;
#if defined(CUSTOM_FREQ2)
    if (mode == atModeUnset)
        return;
    targetMask = mode == atModeOff ? AUTOTUNE_BASE :
                 mode == atModeAuto ? poolMask : AUTOTUNE_BASE | poolMask;
#else
    switch (mode)
    {
    case atModeForced:
        targetMask = poolMask;
        break;
    case atModeAuto:
        targetMask = computeAutoMask(now);
        break;
    default:
        targetMask = AUTOTUNE_BASE;
        break;
    }
#endif

    if (targetMask != activeMask)
        candidate = targetMask;
}

static void ICACHE_RAM_ATTR fillPacket(OTA_AutoTune_s &pkt, uint32_t mask, AutoTuneKind kind,
                                       uint8_t version, uint8_t delay)
{
    pkt.kind = kind;
    pkt.version = version;
    pkt.applyNonce = OtaNonce + delay;
    pkt.base = (mask & AUTOTUNE_BASE) != 0;
    pkt.mask[0] = mask;
    pkt.mask[1] = mask >> 8;
    pkt.mask[2] = mask >> 16;
    pkt.blocked = mask == AUTOTUNE_BASE ? 0 : __builtin_popcount(poolMask & ~mask);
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
    if (!pendingValid && target && target != activeMask && candidateMode == currentMode() && connectionState == connected &&
        denom <= AUTOTUNE_MAX_DENOM)
    {
        // Count from the first telemetry opportunity. Sparse telemetry may
        // permit only one proposal; retry a lost transaction on a fresh nonce.
        fillPacket(pending, target, AT_PROPOSE, ++lastIssuedVersion, AUTOTUNE_APPLY_DELAY);
        pendingValid = true;
        confirmed = false;
        sendsLeft = AUTOTUNE_BURST_SENDS;
    }

    if (pendingValid && (confirmed || !sendsLeft ||
        (int8_t)(pending.applyNonce - OtaNonce) < AUTOTUNE_ACK_WINDOW))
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

bool ICACHE_RAM_ATTR AutoTune_TxPending()
{
    return pendingValid;
}

void ICACHE_RAM_ATTR AutoTune_TxReceive(const OTA_AutoTune_s *pkt)
{
    const uint32_t mask = packetMask(*pkt);
    const uint8_t lead = pkt->applyNonce - OtaNonce;
    if (!autoTuneConfig.channel || InBindingMode || !FHSSusePrimaryFreqBand || FHSSuseDualBand ||
        (pkt->kind != AT_REPORT && pkt->kind != AT_PROPOSE) || lead == 0 || lead > 127)
        return;
#if defined(CUSTOM_FREQ2)
    if (pkt->blocked || (mask != poolMask && (!bandChannel ||
        (mask != AUTOTUNE_BASE && mask != (AUTOTUNE_BASE | poolMask)))))
        return;
#else
    if (pkt->base && mask != AUTOTUNE_BASE && mask != preferredPlan)
        return;
    if (!pkt->base && (!(mask & syncBit) || (mask & ~poolMask) ||
        (mask != poolMask && __builtin_popcount(mask) < AUTOTUNE_MIN_SUBBANDS)))
        return;
#endif

#if defined(ZARNITSA_SLOW_LINK)
    // A repeated RX heartbeat is fresh evidence, even during a pending repair.
    // Never infer receipt from our own ACK or from installing a proposed map.
    if (pkt->kind == AT_REPORT)
    {
        const uint32_t now = millis();
#if defined(PLATFORM_ESP32)
        portENTER_CRITICAL_ISR(&reportMux);
#endif
        lastReport = *pkt;
        lastReportMs = now;
        haveReport = true;
#if defined(PLATFORM_ESP32)
        portEXIT_CRITICAL_ISR(&reportMux);
#endif
    }
#endif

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

#if defined(ZARNITSA_SLOW_LINK)
bool AutoTune_TxLastReport(OTA_AutoTune_s &report, uint32_t &receivedMs)
{
#if defined(PLATFORM_ESP32)
    portENTER_CRITICAL(&reportMux);
#else
    noInterrupts();
#endif
    const bool valid = haveReport;
    report = lastReport;
    receivedMs = lastReportMs;
#if defined(PLATFORM_ESP32)
    portEXIT_CRITICAL(&reportMux);
#else
    interrupts();
#endif
    return valid;
}
#endif

#endif // TARGET_TX

#endif // AUTO_TUNE
