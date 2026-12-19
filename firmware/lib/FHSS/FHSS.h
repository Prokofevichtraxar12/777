#pragma once

#include "targets.h"
#include "random.h"

#if defined(RADIO_SX127X)
#define FreqCorrectionMax ((int32_t)(100000/FREQ_STEP))
#elif defined(RADIO_LR1121)
#define FreqCorrectionMax ((int32_t)(100000/FREQ_STEP)) // TODO - This needs checking !!!
#elif defined(RADIO_SX128X)
#define FreqCorrectionMax ((int32_t)(200000/FREQ_STEP))
#endif
#define FreqCorrectionMin (-FreqCorrectionMax)

#if defined(RADIO_LR1121)
#define FREQ_HZ_TO_REG_VAL(freq) (freq)
#define FREQ_SPREAD_SCALE 1
#else
#define FREQ_HZ_TO_REG_VAL(freq) ((uint32_t)((double)freq/(double)FREQ_STEP))
#define FREQ_SPREAD_SCALE 256
#endif

#define FHSS_SEQUENCE_LEN 256

typedef struct {
    const char  *domain;
    uint32_t    freq_start;
    uint32_t    freq_stop;
    uint32_t    freq_count;
    uint32_t    freq_center;
} fhss_config_t;

extern volatile uint8_t FHSSptr;
extern int32_t FreqCorrection;      // Only used for the SX1276
extern int32_t FreqCorrection_2;    // Only used for the SX1276

// Primary Band
extern uint16_t primaryBandCount;
extern uint32_t freq_spread;
extern uint8_t FHSSsequence[];
extern uint_fast8_t sync_channel;
extern const fhss_config_t *FHSSconfig;

// DualBand Variables
extern bool FHSSusePrimaryFreqBand;
extern bool FHSSuseDualBand;
extern uint16_t secondaryBandCount;
extern uint32_t freq_spread_DualBand;
extern uint8_t FHSSsequence_DualBand[];
extern uint_fast8_t sync_channel_DualBand;
extern const fhss_config_t *FHSSconfigDualBand;

// AUTO_TUNE channel remapping. When active, logical channels from the FHSS
// sequence are translated through FHSSchannelRemap so that jammed sub-bands
// are avoided. The table is a pure function of the RX-issued sub-band mask,
// so TX and RX always compute identical mappings. Primary band only.
extern bool FHSSremapActive;
extern uint8_t FHSSchannelRemap[FHSS_SEQUENCE_LEN];
#if defined(AUTO_TUNE)
extern bool FHSSprobeActive;
extern bool FHSSprobeSlot[FHSS_SEQUENCE_LEN];
#endif

#if defined(ZARNITSA_SLOW_LINK) && defined(AUTO_TUNE) && !defined(CUSTOM_FREQ2)
// Telemetry slots stay inside the CUSTOM_FREQ base band while control hops
// the AUTO_TUNE pool. The jammer sits at the drone; the ground receiver is
// outside its reach, so downlink packets keep the antenna/PA-optimum base
// channels instead of following the control remap into the jammed pool.
// Both sides derive the table from the shared radio profile, so it is
// identical without any extra wire data. Inactive (false) when no usable
// base band is configured: telemetry then follows the control plan.
extern bool FHSStelemetryBaseActive;
extern uint8_t FHSStelemetryChannel[FHSS_SEQUENCE_LEN];
#endif

// version/domain string
extern char version_domain[];

// create and randomise an FHSS sequence
void FHSSrandomiseFHSSsequence(uint32_t seed);
void FHSSrandomiseFHSSsequenceBuild(uint32_t seed, uint32_t freqCount, uint_fast8_t sync_channel, uint8_t *sequence);

// add domain info for Lua
void addDomainInfo(char *version_domain, uint8_t maxlen);

static inline uint32_t FHSSgetMinimumFreq(void)
{
    return FHSSconfig->freq_start;
}

static inline uint32_t FHSSgetMaximumFreq(void)
{
    return FHSSconfig->freq_stop;
}

// The number of frequencies for this regulatory domain
static inline uint32_t FHSSgetChannelCount(void)
{
    if (FHSSusePrimaryFreqBand)
    {
        return FHSSconfig->freq_count;
    }
    else
    {
        return FHSSconfigDualBand->freq_count;
    }
}

// get the number of entries in the FHSS sequence
static inline uint16_t FHSSgetSequenceCount()
{
    if (FHSSuseDualBand) // Use the smaller of the 2 bands as not to go beyond the max index for each sequence.
    {
        if (primaryBandCount < secondaryBandCount)
        {
            return primaryBandCount;
        }
        else
        {
            return secondaryBandCount;
        }
    }

    if (FHSSusePrimaryFreqBand)
    {
        return primaryBandCount;
    }
    else
    {
        return secondaryBandCount;
    }
}

// Translate a logical channel through the AUTO_TUNE remap table.
// Identity when the feature is disabled or not compiled in.
static inline uint8_t FHSSmapChannel(uint8_t channel)
{
#if defined(AUTO_TUNE)
    if (FHSSremapActive)
    {
        return FHSSchannelRemap[channel];
    }
#endif
    return channel;
}

// Probe slots are selected from the shared seeded sequence, not a local timer.
// RX quality accounting and both radios must resolve the exact same channel.
static inline uint8_t FHSSgetCurrChannel()
{
    const uint8_t index = FHSSptr;
#if defined(CUSTOM_FREQ2)
    // The two passes may assign the same logical channel to different
    // bands. Look up by hop, not by logical channel or local packet count.
    return FHSSchannelRemap[index];
#else
    const uint8_t channel = FHSSsequence[index];
#if defined(AUTO_TUNE)
    if (FHSSprobeActive && FHSSprobeSlot[index])
    {
        return channel;
    }
#endif
    return FHSSmapChannel(channel);
#endif
}

// get the initial frequency, which is also the sync channel
static inline uint32_t FHSSgetInitialFreq()
{
    if (FHSSusePrimaryFreqBand)
    {
        // The sync channel is never remapped (AUTO_TUNE keeps it usable),
        // apply the map anyway for symmetry with the hop path.
        return FHSSconfig->freq_start + (FHSSmapChannel(sync_channel) * freq_spread / FREQ_SPREAD_SCALE) - FreqCorrection;
    }
    else
    {
        return FHSSconfigDualBand->freq_start + (sync_channel_DualBand * freq_spread_DualBand / FREQ_SPREAD_SCALE);
    }
}

// Get the current sequence pointer
static inline uint8_t FHSSgetCurrIndex()
{
    return FHSSptr;
}

// Is the current frequency the sync frequency
static inline uint8_t FHSSonSyncChannel()
{
    if (FHSSusePrimaryFreqBand)
    {
        return FHSSsequence[FHSSptr] == sync_channel;
    }
    else
    {
        return FHSSsequence_DualBand[FHSSptr] == sync_channel_DualBand;
    }
}

// Set the sequence pointer, used by RX on SYNC
static inline void FHSSsetCurrIndex(const uint8_t value)
{
    FHSSptr = value % FHSSgetSequenceCount();
}

// Resolve a hop already selected by the slot clock, including after a
// flash write during which the synthesizer could not be programmed.
static inline uint32_t FHSSgetCurrFreq()
{
    if (FHSSusePrimaryFreqBand)
    {
        return FHSSconfig->freq_start + (freq_spread * FHSSgetCurrChannel() / FREQ_SPREAD_SCALE) - FreqCorrection;
    }
    else
    {
        return FHSSconfigDualBand->freq_start + (freq_spread_DualBand * FHSSsequence_DualBand[FHSSptr] / FREQ_SPREAD_SCALE);
    }
}

static inline uint32_t FHSSgetNextFreq()
{
    FHSSptr = (FHSSptr + 1) % FHSSgetSequenceCount();
    return FHSSgetCurrFreq();
}

#if defined(ZARNITSA_SLOW_LINK) && defined(AUTO_TUNE) && !defined(CUSTOM_FREQ2)
// Dedicated downlink slots: every denom-th slot, never in STD (1:1) mode.
// RX checks the slot it enters, TX the slot it prepares: same formula.
static inline bool FHSSisTelemetrySlot(uint8_t nonce, uint8_t denom)
{
    return denom > 1 && nonce % denom == 0;
}

// Frequency of the current slot's telemetry channel. Same pointer as
// FHSSgetCurrFreq(), but resolves through the base-band table instead of
// the control remap. Callers must check FHSStelemetryBaseActive first.
static inline uint32_t FHSSgetTelemetryFreq()
{
    const uint8_t channel = FHSStelemetryChannel[FHSSsequence[FHSSptr]];
    return FHSSconfig->freq_start + (freq_spread * channel / FREQ_SPREAD_SCALE) - FreqCorrection;
}
#endif

static inline const char *FHSSgetRegulatoryDomain()
{
    if (FHSSusePrimaryFreqBand)
    {
        return FHSSconfig->domain;
    }
    else
    {
        return FHSSconfigDualBand->domain;
    }
}

// Get frequency offset by half of the domain frequency range
static inline uint32_t FHSSGeminiFreq(uint8_t FHSSsequenceIdx)
{
    uint32_t freq;
    uint32_t numfhss = FHSSgetChannelCount();
    uint8_t offSetIdx = (FHSSsequenceIdx + (numfhss / 2)) % numfhss;

    if (FHSSusePrimaryFreqBand)
    {
        freq = FHSSconfig->freq_start + (freq_spread * FHSSmapChannel(offSetIdx) / FREQ_SPREAD_SCALE) - FreqCorrection_2;
    }
    else
    {
        freq = FHSSconfigDualBand->freq_start + (freq_spread_DualBand * offSetIdx / FREQ_SPREAD_SCALE);
    }

    return freq;
}

static inline uint32_t FHSSgetGeminiFreq()
{
    if (FHSSuseDualBand)
    {
        // When using Dual Band there is no need to calculate an offset frequency. Unlike Gemini with 2 frequencies in the same band.
        return FHSSconfigDualBand->freq_start + (FHSSsequence_DualBand[FHSSptr] * freq_spread_DualBand / FREQ_SPREAD_SCALE);
    }
    else
    {
        if (FHSSusePrimaryFreqBand)
        {
            return FHSSGeminiFreq(FHSSsequence[FHSSgetCurrIndex()]);
        }
        else
        {
            return FHSSGeminiFreq(FHSSsequence_DualBand[FHSSgetCurrIndex()]);
        }
    }
}

static inline uint32_t FHSSgetInitialGeminiFreq()
{
    if (FHSSuseDualBand)
    {
        return FHSSconfigDualBand->freq_start + (sync_channel_DualBand * freq_spread_DualBand / FREQ_SPREAD_SCALE);
    }
    else
    {
        if (FHSSusePrimaryFreqBand)
        {
            return FHSSGeminiFreq(sync_channel);
        }
        else
        {
            return FHSSGeminiFreq(sync_channel_DualBand);
        }
    }
}
