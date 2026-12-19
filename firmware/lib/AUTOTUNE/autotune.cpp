#include "autotune.h"

#if defined(AUTO_TUNE)

#include <string.h>
#include "FHSS.h"
#include "device.h"
#include "common.h"
#if defined(UNIT_TEST)
#include "SX1280_Regs.h"
#endif
#include "logging.h"

// build_flags.py validates the integer lists before passing them to the compiler.
static constexpr uint16_t configValues[] = {AUTO_TUNE};
static_assert(sizeof(configValues) / sizeof(*configValues) == 5, "Invalid AUTO_TUNE");
#if defined(CUSTOM_FREQ)
static constexpr uint16_t baseValues[] = {CUSTOM_FREQ};
#endif

static constexpr uint32_t PREFERRED = 1UL << AUTOTUNE_SUBBANDS;
static constexpr uint8_t OUTSIDE = 0xff;
static constexpr uint8_t FORMAT = 1;
static constexpr uint8_t REPLY_COUNT = 3;
static uint8_t chSubBand[FHSS_SEQUENCE_LEN];
static bool baseChannel[FHSS_SEQUENCE_LEN];
static uint32_t poolMask;
static uint32_t preferredMask;
static volatile uint32_t activeMask;
static uint8_t activeVersion;
static volatile bool pendingValid;
static uint8_t pendingVersion;
static uint8_t pendingApplyNonce;
static uint32_t pendingMask;

#if defined(TARGET_RX)
static volatile uint8_t sbLqEma[AUTOTUNE_SUBBANDS];
static volatile uint8_t sbSamples[AUTOTUNE_SUBBANDS];
static uint32_t healthyMask;
enum atMode_e { atModeUnknown, atModeOff, atModeAuto, atModeForced };
static volatile atMode_e previousMode;
static uint32_t lastEvalMs, lastSwitchMs;
// Only the loop publishes the desired plan. The radio callbacks own the
// transaction, including its nonce, so a slow loop cannot miss the first send.
static volatile uint32_t desiredMask;
static volatile bool confirmed;
static uint8_t lastIssuedVersion;
static uint8_t lastSendNonce;
static bool sentLastSlot;
#elif defined(TARGET_TX)
static uint8_t repliesLeft, nextReplyNonce;
#endif

static bool inBand(uint32_t freq, uint16_t low, uint16_t high)
{
    return low && low < high &&
           freq >= FREQ_HZ_TO_REG_VAL(low * 1000000UL) &&
           freq <= FREQ_HZ_TO_REG_VAL(high * 1000000UL);
}

static void buildSubBandTable()
{
    const uint32_t count = FHSSconfig->freq_count;
    uint32_t usable = 0, baseCount = 0;
    for (uint32_t ch = 0; ch < count; ++ch)
    {
        // Test actual synth register values, not overlapping bin edges.
        const uint32_t freq = FHSSconfig->freq_start + ch * freq_spread / FREQ_SPREAD_SCALE;
        const bool inside = inBand(freq, configValues[1], configValues[2]) ||
                            inBand(freq, configValues[3], configValues[4]);
        chSubBand[ch] = inside ? usable++ : OUTSIDE;
#if defined(CUSTOM_FREQ)
        baseChannel[ch] = inBand(freq, baseValues[0], baseValues[1]);
#else
        baseChannel[ch] = true;
#endif
        baseCount += baseChannel[ch];
    }
    poolMask = preferredMask = 0;
    for (uint32_t ch = 0; ch < count; ++ch)
    {
        if (!baseCount)
            baseChannel[ch] = true;
        if (chSubBand[ch] == OUTSIDE)
            continue;
        // Divide only usable channels into bins. Gaps and empty bins must
        // never count towards the minimum number of available sub-bands.
        const uint8_t sb = chSubBand[ch] * AUTOTUNE_SUBBANDS / usable;
        chSubBand[ch] = sb;
        poolMask |= 1UL << sb;
        if (baseChannel[ch])
            preferredMask |= 1UL << sb;
    }

    // One real measurement per bin per seeded sequence, spread across its
    // blocks. No global reset of LQ and no dependence on local clock drift.
    memset(FHSSprobeSlot, 0, sizeof(FHSSprobeSlot));
    uint32_t seen = 0;
    for (uint16_t i = 0; i < primaryBandCount; ++i)
    {
        const uint8_t sb = chSubBand[FHSSsequence[i]];
        if (sb != OUTSIDE && !(seen & (1UL << sb)) &&
            i / count == sb % (primaryBandCount / count))
        {
            FHSSprobeSlot[i] = true;
            seen |= 1UL << sb;
        }
    }
}

static void ICACHE_RAM_ATTR installMap(uint32_t mask)
{
    const uint32_t freqCount = FHSSconfig->freq_count;
    uint8_t allowed[FHSS_SEQUENCE_LEN];
    uint32_t allowedCount = 0;
    for (uint32_t ch = 0; ch < freqCount; ch++)
    {
        const uint8_t sb = chSubBand[ch];
        const bool usable = !mask ? baseChannel[ch] :
            sb != OUTSIDE && (mask & (1UL << sb)) && (!(mask & PREFERRED) || baseChannel[ch]);
        FHSSchannelRemap[ch] = usable || ch == sync_channel ? ch : OUTSIDE;
        if (usable)
            allowed[allowedCount++] = ch;
    }
    // Keep just the rendezvous hop, not its entire bin, if sync is excluded.
    uint32_t next = 0;
    for (uint32_t ch = 0; ch < freqCount; ch++)
    {
        if (FHSSchannelRemap[ch] == OUTSIDE)
        {
            FHSSchannelRemap[ch] = allowed[next];
            if (++next == allowedCount)
                next = 0;
        }
    }
    FHSSremapActive = allowedCount != freqCount;
    FHSSprobeActive = mask && mask != poolMask;
    activeMask = mask;
}

void ICACHE_RAM_ATTR AutoTune_MaybeApply(uint8_t nonce)
{
    if (pendingValid && (int8_t)(nonce - pendingApplyNonce) >= 0)
    {
        pendingValid = false;
#if defined(TARGET_RX)
        if (!confirmed)
            return; // proposal or all replies lost: retry from a fresh telemetry slot
#elif defined(TARGET_TX)
        if (repliesLeft == REPLY_COUNT)
            return; // no uplink slot available for an echo
#endif
        activeVersion = pendingVersion;
        installMap(pendingMask);
    }
}

static void ICACHE_RAM_ATTR encode(OTA_AutoTune_s *pkt, bool snapshot)
{
    const uint32_t mask = snapshot ? activeMask : pendingMask;
    pkt->format = FORMAT;
    pkt->version = snapshot ? activeVersion : pendingVersion;
    pkt->preferred = (mask & PREFERRED) != 0;
    pkt->snapshot = snapshot;
    pkt->applyNonce = snapshot ? OtaNonce : pendingApplyNonce;
    pkt->mask[0] = mask;
    pkt->mask[1] = mask >> 8;
    pkt->mask[2] = mask >> 16;
    pkt->blocked = mask ? __builtin_popcount(poolMask & ~mask) : 0;
}

static bool ICACHE_RAM_ATTR decode(const OTA_AutoTune_s *pkt, uint32_t &mask)
{
    mask = pkt->mask[0] | (pkt->mask[1] << 8) | (pkt->mask[2] << 16);
    if (!configValues[0] || !poolMask || pkt->format != FORMAT || (mask & ~poolMask))
        return false;
    if (pkt->preferred)
    {
        if (!preferredMask || mask != preferredMask)
            return false;
        mask |= PREFERRED;
    }
    return true;
}

void ICACHE_RAM_ATTR AutoTune_ResetPending()
{
    pendingValid = false;
#if defined(TARGET_RX)
    sentLastSlot = false;
    desiredMask = activeMask;
    previousMode = atModeUnknown;
#endif
}

void AutoTune_Init()
{
    buildSubBandTable();
    activeVersion = 0;
    installMap(0);
    AutoTune_ResetPending();

#if defined(TARGET_RX)
    healthyMask = poolMask;
    lastIssuedVersion = 0;
    lastEvalMs = lastSwitchMs = 0;
    for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
    {
        sbLqEma[sb] = 100;
        sbSamples[sb] = 0;
    }
#endif

    DBGLN("AUTO_TUNE ch=%u pool=%06lx", configValues[0], (unsigned long)poolMask);
}

#if defined(TARGET_RX)

void ICACHE_RAM_ATTR AutoTune_RxSlot(bool packetReceived)
{
    if (!configValues[0] || connectionState != connected || !FHSSusePrimaryFreqBand)
    {
        return; // do not poison sub-band stats while scanning/disconnected
    }
    // Quality is credited to the sub-band of the frequency actually used,
    // i.e. after the remap: blocked sub-bands must not collect samples
    // from slots that were hopped to an allowed frequency.
    const uint8_t sb = chSubBand[FHSSgetCurrChannel()];
    if (sb == OUTSIDE)
        return;
    sbLqEma[sb] = (uint8_t)(((uint16_t)sbLqEma[sb] * 7 + (packetReceived ? 100 : 0)) / 8);
    if (sbSamples[sb] != 0xff)
    {
        sbSamples[sb]++;
    }
}

static atMode_e currentMode()
{
    const uint16_t channel = configValues[0];
    if (!channel)
        return atModeOff;
    if (channel > 16)
    {
        return atModeAuto;
    }
    const uint32_t chValue = ChannelData[channel - 1];
    if (chValue == CRSF_CHANNEL_VALUE_UNSET)
        return atModeUnknown;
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
    // Keep measured health separate from the forced/off/fallback maps.
    for (uint8_t sb = 0; sb < AUTOTUNE_SUBBANDS; sb++)
    {
        const uint32_t bitMask = 1UL << sb;
        if (!(poolMask & bitMask) || sbSamples[sb] < AUTOTUNE_MIN_SAMPLES)
            continue;
        const uint8_t lq = sbLqEma[sb];
        if (lq < AUTOTUNE_LQ_BLOCK)
            healthyMask &= ~bitMask;
        else if (lq > AUTOTUNE_LQ_UNBLOCK)
            healthyMask |= bitMask;
    }

#if defined(CUSTOM_FREQ)
    if (preferredMask && (healthyMask & preferredMask) == preferredMask)
        return PREFERRED | preferredMask;
#endif
    uint32_t mask = healthyMask;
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

void AutoTune_RxUpdate(uint32_t now)
{
    if (!configValues[0] || !poolMask || connectionState != connected ||
        now - lastEvalMs < AUTOTUNE_EVAL_PERIOD_MS)
        return;
    lastEvalMs = now;

    const atMode_e mode = currentMode();
    if (mode == atModeUnknown)
        return;
    const uint32_t target = mode == atModeOff ? 0 :
                            mode == atModeForced ? poolMask : computeAutoMask();
    // Never delay an operator command behind the automatic anti-flap timer.
    if (mode != previousMode || now - lastSwitchMs >= AUTOTUNE_MIN_DWELL_MS)
    {
        if (target != desiredMask)
            lastSwitchMs = now;
        desiredMask = target;
        previousMode = mode;
    }
}

bool ICACHE_RAM_ATTR AutoTune_RxGetTelemetry(OTA_AutoTune_s *pkt)
{
    if (!configValues[0] || !poolMask || connectionState != connected ||
        !FHSSusePrimaryFreqBand || ExpressLRS_currTlmDenom <= 1 ||
        ExpressLRS_currTlmDenom > AUTOTUNE_MAX_TLM_DENOM)
        return false;
    // Leave at least every other slot to normal telemetry.
    if (sentLastSlot)
    {
        sentLastSlot = false;
        return false;
    }
    if (!pendingValid)
    {
        const uint32_t target = desiredMask;
        if (target == activeMask)
            return false;
        pendingMask = target;
        pendingVersion = ++lastIssuedVersion & 0x0f;
        pendingApplyNonce = OtaNonce + AUTOTUNE_APPLY_DELAY;
        confirmed = false;
        pendingValid = true;
    }
    else if (confirmed || (uint8_t)(OtaNonce - lastSendNonce) < 6 ||
             (int8_t)(pendingApplyNonce - OtaNonce) < 6)
        return false;
    lastSendNonce = OtaNonce;
    sentLastSlot = true;
    encode(pkt, false);
    return true;
}

void ICACHE_RAM_ATTR AutoTune_RxReceive(const OTA_AutoTune_s *pkt)
{
    uint32_t mask;
    if (!decode(pkt, mask))
        return;
    if (pkt->snapshot)
    {
        // TX is authoritative about the current hop after a reset or a lost
        // echo. Never change the frequency of the slot already in progress.
        if (!pendingValid && activeMask != mask)
        {
            pendingVersion = pkt->version;
            pendingMask = mask;
            pendingApplyNonce = OtaNonce + 1;
            pendingValid = confirmed = true;
        }
    }
    else if (pendingValid && pendingVersion == pkt->version &&
             pendingApplyNonce == pkt->applyNonce && pendingMask == mask)
    {
        confirmed = true;
    }
}

#endif // TARGET_RX

#if defined(TARGET_TX)

void ICACHE_RAM_ATTR AutoTune_TxReceive(const OTA_AutoTune_s *pkt)
{
    uint32_t mask;
    const uint8_t delay = pkt->applyNonce - OtaNonce;
    if (pendingValid || pkt->snapshot || !delay || delay > AUTOTUNE_APPLY_DELAY ||
        !decode(pkt, mask))
        return;
    pendingMask = mask;
    pendingVersion = pkt->version;
    pendingApplyNonce = pkt->applyNonce;
    repliesLeft = REPLY_COUNT;
    nextReplyNonce = OtaNonce + 1;
    pendingValid = true;
    DBGLN("AUTO_TUNE mask v%u blocked=%u", pkt->version, pkt->blocked);
}

bool ICACHE_RAM_ATTR AutoTune_TxGetReply(OTA_AutoTune_s *pkt, bool onSync)
{
    if (!configValues[0] || !poolMask || !FHSSusePrimaryFreqBand)
        return false;
    if (pendingValid)
    {
        if (!repliesLeft || (int8_t)(OtaNonce - nextReplyNonce) < 0)
            return false;
        --repliesLeft;
        nextReplyNonce = OtaNonce + 7;
    }
    else if (!onSync)
        return false;
    encode(pkt, !pendingValid);
    return true;
}

#endif // TARGET_TX

#endif // AUTO_TUNE
