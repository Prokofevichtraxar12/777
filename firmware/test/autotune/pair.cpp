// Host simulation of two radios sharing only the clock and seeded sequence.
// Run with python3 firmware/test/autotune/run.py.
#include <cassert>
#include <cstring>
#include "SX1280_Regs.h"
#include "FHSS.h"
#include "device.h"
#include "common.h"
#include "logging.h"
#include "autotune.h"

const fhss_config_t grid = {"ISM2G4", FREQ_HZ_TO_REG_VAL(2400400000),
    FREQ_HZ_TO_REG_VAL(2479400000), 80, 2440000000};
const fhss_config_t *FHSSconfig = &grid;
uint32_t freq_spread = (grid.freq_stop - grid.freq_start) * FREQ_SPREAD_SCALE / 79;
uint16_t primaryBandCount = 240;
uint_fast8_t sync_channel = 40;
uint8_t FHSSsequence[FHSS_SEQUENCE_LEN];
volatile uint8_t FHSSptr, OtaNonce;
bool FHSSusePrimaryFreqBand = true;
uint8_t ExpressLRS_currTlmDenom = 16;
connectionState_e connectionState = connected;
uint32_t ChannelData[CRSF_NUM_CHANNELS];
bool FHSSremapActive;
uint8_t FHSSchannelRemap[FHSS_SEQUENCE_LEN];
bool FHSSprobeActive;
bool FHSSprobeSlot[FHSS_SEQUENCE_LEN];

namespace tx {
bool FHSSremapActive;
uint8_t FHSSchannelRemap[FHSS_SEQUENCE_LEN];
bool FHSSprobeActive;
bool FHSSprobeSlot[FHSS_SEQUENCE_LEN];
#define TARGET_TX
#include "autotune.cpp"
#undef TARGET_TX
}
#define TARGET_RX
#include "autotune.cpp"
#undef TARGET_RX

static_assert(sizeof(OTA_Packet4_s) == 8 && sizeof(OTA_Packet8_s) == 13, "OTA size");

static void checkPair()
{
    assert(FHSSremapActive == tx::FHSSremapActive);
    assert(FHSSprobeActive == tx::FHSSprobeActive);
    assert(!memcmp(FHSSprobeSlot, tx::FHSSprobeSlot, primaryBandCount));
    assert(!memcmp(FHSSchannelRemap, tx::FHSSchannelRemap, grid.freq_count));
    assert(FHSSmapChannel(sync_channel) == sync_channel);
}

static void change(uint8_t nonce, bool loseReplies = false)
{
    OTA_AutoTune_s proposal{}, reply{};
    OtaNonce = nonce;
    assert(AutoTune_RxGetTelemetry(&proposal));
    assert(proposal.applyNonce == uint8_t(nonce + 24));
    tx::AutoTune_TxReceive(&proposal);
    const uint32_t before = activeMask;
    int replies = 0;
    for (int i = 1; i < 24; ++i)
    {
        ++OtaNonce;
        if (tx::AutoTune_TxGetReply(&reply, false))
        {
            // Drop the first two echoes to exercise retransmission.
            if (++replies == 3 && !loseReplies)
                AutoTune_RxReceive(&reply);
        }
        if (i == 16)
            assert(!AutoTune_RxGetTelemetry(&proposal)); // normal LinkStats slot
        AutoTune_MaybeApply(OtaNonce);
        tx::AutoTune_MaybeApply(OtaNonce);
        assert(activeMask == before && tx::activeMask == before);
    }
    assert(replies == 3);
    ++OtaNonce;
    AutoTune_MaybeApply(OtaNonce);
    tx::AutoTune_MaybeApply(OtaNonce);
    if (loseReplies)
    {
        assert(activeMask == before);
        assert(tx::AutoTune_TxGetReply(&reply, true) && reply.snapshot);
        AutoTune_RxReceive(&reply);
        AutoTune_MaybeApply(++OtaNonce);
    }
    assert(activeMask == desiredMask);
    checkPair();
}

int main()
{
    for (unsigned i = 0; i < primaryBandCount; ++i)
        FHSSsequence[i] = (i * 13 + 40) % 80;
    AutoTune_Init();
    tx::AutoTune_Init();
    checkPair();
    if (configValues[0] == 7)
    {
        ChannelData[6] = CRSF_CHANNEL_VALUE_UNSET;
        AutoTune_RxUpdate(500);
        assert(!desiredMask);
    }
    ChannelData[6] = 992;
    AutoTune_RxUpdate(1000);
    OTA_AutoTune_s pkt{};
    if (!configValues[0] || !poolMask)
    {
        assert(!AutoTune_RxGetTelemetry(&pkt));
        assert(!tx::AutoTune_TxGetReply(&pkt, true));
        assert(!FHSSremapActive);
        return 0;
    }
    assert(poolMask == AUTOTUNE_MASK_FULL);
    for (uint8_t ratio : {1, 32, 64, 128})
    {
        ExpressLRS_currTlmDenom = ratio;
        assert(!AutoTune_RxGetTelemetry(&pkt));
    }
    ExpressLRS_currTlmDenom = 16;
    // Lost downlink: no switch, even if a non-matching reply arrives.
    assert(AutoTune_RxGetTelemetry(&pkt));
    ++pkt.version;
    AutoTune_RxReceive(&pkt);
    AutoTune_MaybeApply(24);
    assert(activeMask == 0);
    assert(!AutoTune_RxGetTelemetry(&pkt));
    change(240); // 8-bit nonce wrap

    // Degrade one measured bin; remapped successes must not revive it.
    FHSSptr = 0;
    while (FHSSsequence[FHSSptr] != 20)
        ++FHSSptr;
    const uint8_t bad = chSubBand[20];
    assert(bad < 24);
    for (int i = 0; i < 12; ++i)
        AutoTune_RxSlot(false);
    AutoTune_RxUpdate(6000);
    change(32);
    assert(!(activeMask & (1UL << bad)));
    int probes = 0;
    for (FHSSptr = 0; FHSSptr < primaryBandCount; ++FHSSptr)
    {
        const uint8_t ch = FHSSgetCurrChannel();
        assert(ch == sync_channel || chSubBand[ch] != OUTSIDE);
        if (chSubBand[ch] == bad)
            ++probes;
        else
            AutoTune_RxSlot(true);
    }
    assert(probes == 1 && sbSamples[bad] == 12);
    AutoTune_RxUpdate(40000);
    assert(desiredMask == activeMask); // no unconditional reopening on a timer
    for (int cycle = 0; cycle < 12; ++cycle)
        for (FHSSptr = 0; FHSSptr < primaryBandCount; ++FHSSptr)
            AutoTune_RxSlot(true);
    AutoTune_RxUpdate(45000);
    change(64, true);
    assert(activeMask & (1UL << bad));

    if (configValues[0] > 16)
    {
        ChannelData[6] = 191;
        AutoTune_RxUpdate(51000);
        assert(desiredMask == activeMask);
        return 0;
    }
    ChannelData[6] = 1792;
    AutoTune_RxUpdate(45500);
    if (activeMask != poolMask)
        change(96);
    assert(activeMask == poolMask && !FHSSprobeActive);
    for (int ch = 0; ch < 80; ++ch)
    {
        const uint8_t f = FHSSmapChannel(ch);
        assert(f < 32 || f >= 48 || f == sync_channel);
        if (ch < 32 || ch >= 48)
            assert(f == ch);
    }
    ChannelData[6] = 191;
    AutoTune_RxUpdate(46000);
    change(128);
    assert(!activeMask && !FHSSprobeActive);
#ifdef CUSTOM_FREQ
    for (int ch = 0; ch < 80; ++ch)
    {
        const uint8_t f = FHSSmapChannel(ch);
        assert((f >= 10 && f < 30) || f == sync_channel);
    }
#else
    assert(!FHSSremapActive);
#endif

    // A new sync invalidates an earlier promise, including its old nonce.
    ChannelData[6] = 1792;
    AutoTune_RxUpdate(46500);
    assert(AutoTune_RxGetTelemetry(&pkt));
    tx::AutoTune_TxReceive(&pkt);
    AutoTune_ResetPending();
    tx::AutoTune_ResetPending();
    AutoTune_MaybeApply(pkt.applyNonce);
    tx::AutoTune_MaybeApply(pkt.applyNonce);
    assert(!activeMask);
    checkPair();
}
