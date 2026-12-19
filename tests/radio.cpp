// Two independent firmware instances, one simulated clock and RF domain.
// Build via tests/radio.sh. No Arduino framework or connected boards needed.
#include <cassert>
#include "autotune.h"
#include "FHSS.h"
#include "common.h"
#include "device.h"
#include "logging.h"
#include "SX1280_Regs.h"
#include "../firmware/lib/CONFIG/volatile_binding.h"

static uint32_t nowMs;
Stream *BackpackOrLogStrm = &Serial;
connectionState_e connectionState = connected;
bool InBindingMode = false, connectionHasModelMatch = true, teamraceHasModelMatch = true;
uint8_t ExpressLRS_currTlmDenom;
uint32_t ChannelData[CRSF_NUM_CHANNELS];
const fhss_config_t domain = {"ISM2G4", FREQ_HZ_TO_REG_VAL(2400400000),
                              FREQ_HZ_TO_REG_VAL(2479400000), 80, 2440000000};
const fhss_config_t *FHSSconfig = &domain;
uint32_t freq_spread = (domain.freq_stop - domain.freq_start) * FREQ_SPREAD_SCALE / 79;
uint_fast8_t sync_channel = 40;
volatile uint8_t FHSSptr;
uint8_t FHSSsequence[FHSS_SEQUENCE_LEN], FHSSchannelRemap[FHSS_SEQUENCE_LEN];
bool FHSSremapActive, FHSSusePrimaryFreqBand = true, FHSSuseDualBand = false;

namespace rx {
unsigned long millis() { return nowMs; }
#define TARGET_RX 1
#include "autotune.cpp"
#undef TARGET_RX
}
namespace tx {
bool FHSSremapActive;
uint8_t FHSSchannelRemap[FHSS_SEQUENCE_LEN];
#define TARGET_TX 1
#include "autotune.cpp"
#undef TARGET_TX
}

static void reset(uint8_t denom = 16)
{
    nowMs = 0;
    OtaNonce = 0;
    ExpressLRS_currTlmDenom = denom;
    ChannelData[6] = CRSF_CHANNEL_VALUE_MID;
    rx::AutoTune_Init();
    tx::AutoTune_Init();
    nowMs = AUTOTUNE_MIN_DWELL_MS;
}

static void sample(uint8_t channel, bool good, bool telemetry = false)
{
    FHSSsequence[0] = channel;
    for (unsigned i = 0; i < AUTOTUNE_MIN_SAMPLES; ++i)
        rx::AutoTune_RxSlot(good, telemetry);
}

static void checkMaps()
{
    assert(rx::activeMask == tx::activeMask);
    assert(FHSSremapActive == tx::FHSSremapActive);
    for (unsigned ch = 0; ch < 80; ++ch)
    {
        const unsigned actual = FHSSmapChannel(ch);
        assert(actual == (tx::FHSSremapActive ? tx::FHSSchannelRemap[ch] : ch));
        assert(actual < 80);
        if (FHSSremapActive)
            assert(actual < 42 || actual >= 57);
    }
    assert(FHSSmapChannel(sync_channel) == sync_channel);
}

static void testQuality()
{
    reset();
    checkMaps();
    sample(0, false, true);
    assert(rx::sbSamples[0] == 0);
    sample(0, false);
    sample(4, false);
    assert(rx::computeAutoMask(nowMs) == rx::poolMask); // no healthy reference
    sample(8, true);
    sample(sync_channel, false);
    assert(rx::computeAutoMask(nowMs) == (rx::poolMask & ~1U));
    rx::installMap(rx::poolMask & ~3U);
    sample(0, true);
    assert(rx::sbSamples[0] == AUTOTUNE_MIN_SAMPLES); // remapped slots count elsewhere
    assert(rx::computeAutoMask(30000) == (rx::poolMask & ~2U)); // one probe
    assert(rx::sbSamples[2] == 2 * AUTOTUNE_MIN_SAMPLES);
    rx::installMap(rx::syncBit | 7U);
    assert(rx::computeAutoMask(31000) == (rx::syncBit | 7U));
    ChannelData[6] = CRSF_CHANNEL_VALUE_UNSET;
    assert(rx::currentMode() == rx::atModeOff);
    for (uint8_t denom : {1, 32, 64, 128})
    {
        reset(denom);
        sample(0, false);
        sample(4, true);
        rx::AutoTune_RxUpdate(nowMs);
        assert(!rx::candidate);
    }
}

#if defined(ZARNITSA_SLOW_LINK)
static void testSlowLink()
{
    using namespace Zarnitsa;
    assert(periodUs(7) == 142857 && periodUs(14) == 71429 && periodUs(24) == 41667);
    assert(validRate(9) == 0 && !maySelect(3, false));
    for (unsigned i = 0; i < rateCount; ++i)
        assert(maySelect(i, false) && !maySelect(i, true));
    assert(uplinkNonce(0, false, true) == 0);
    for (auto hz : {7, 14, 24})
    {
        const uint32_t interval = periodUs(hz);
        assert(quietWindow(interval / 2, interval));
        assert(!quietWindow(airtimeUs, interval));
        assert(!quietWindow(interval - airtimeUs - replyDelayUs, interval));
        for (auto denom : {2, 4, 8, 16})
        {
            uint8_t upstream = 255, downstream = 0;
            bool receiving = false;
            for (int slot = 0; slot < 1024; ++slot)
            {
                upstream = uplinkNonce(upstream, receiving, false);
                assert(upstream == downstream);
                ++downstream;
                receiving = downstream % denom == 0;
                if (receiving)
                {
                    ++upstream; // TX_DONE opens the reply window
                    assert(upstream == downstream && upstream % hopInterval == 0);
                }
            }
        }
    }
    uint8_t hops[sequenceLength] = {};
    for (unsigned i = 0; i < 2 * channels; ++i)
        hops[i] = (i + sync_channel) % channels;
    insertSyncHops(hops);
    unsigned gap = 0;
    for (unsigned block = 0; block < 2; ++block)
    {
        unsigned seen[channels] = {};
        for (unsigned i = 0; i < expanded; ++i)
        {
            const auto ch = hops[block * expanded + i];
            assert(ch < channels);
            ++seen[ch];
            gap = ch == sync_channel ? 0 : gap + 1;
            assert(gap <= group);
        }
        for (unsigned ch = 0; ch < channels; ++ch)
            assert(seen[ch] == (ch == sync_channel ? 8U : 1U));
    }
}

static void testNoise()
{
    reset(4);
    sample(0, true);
    rx::AutoTune_RxNoise(0);
    rx::AutoTune_RxNoise(-127);
    assert(!rx::noiseSamples[0]);
    for (int channel : {0, 4, 8, 40})
    {
        sample(channel, true);
        for (int i = 0; i < AUTOTUNE_MIN_SAMPLES; ++i)
            rx::AutoTune_RxNoise(-72);
    }
    assert(rx::computeAutoMask(nowMs) == rx::poolMask); // uniform background
    sample(12, true);
    for (int i = 0; i < AUTOTUNE_MIN_SAMPLES; ++i)
        rx::AutoTune_RxNoise(-104);
    assert(rx::computeAutoMask(nowMs) == (rx::poolMask & ~1U));
    rx::installMap(rx::poolMask & ~1U);
    FHSSsequence[0] = 0;
    rx::AutoTune_RxNoise(-70);
    assert(rx::noiseSamples[0] == AUTOTUNE_MIN_SAMPLES); // physical channel only
    rx::AutoTune_ResetLink();
    assert(!rx::noiseSamples[0] && !rx::noiseSamples[3]);
}

static void testFullDomain()
{
    reset(4);
    for (auto cfg : {&rx::autoTuneConfig, &tx::autoTuneConfig})
        *cfg = {17, {2400, 0}, {2480, 0}};
    rx::buildSubBandTable();
    tx::buildSubBandTable();
    assert(rx::poolMask == AUTOTUNE_MASK_FULL && rx::poolMask == tx::poolMask);
    rx::installMap(rx::poolMask);
    tx::installMap(tx::poolMask);
    ChannelData[6] = CRSF_CHANNEL_VALUE_1000; // not controlled by CH7
    for (unsigned channel = 0; channel < 80; ++channel)
    {
        assert(FHSSmapChannel(channel) == channel);
        FHSSsequence[0] = channel;
        for (unsigned slot = 0; slot < Zarnitsa::hopInterval; ++slot)
        {
            rx::AutoTune_RxSlot(true, false);
            rx::AutoTune_RxNoise(channel >= 77 ? -64 : -102);
        }
    }
    rx::AutoTune_RxUpdate(nowMs);
    const uint32_t reduced = AUTOTUNE_MASK_FULL & ~(1UL << 23);
    assert(rx::candidate == reduced);
    OTA_AutoTune_s packet = {};
    assert(!rx::AutoTune_RxGetTelemetry(&packet));
    OtaNonce = 240;
    assert(rx::AutoTune_RxGetTelemetry(&packet));
    tx::AutoTune_TxReceive(&packet);
    assert(tx::AutoTune_TxGetConfirmation(&packet));
    tx::AutoTune_TxConfirmationSent();
    rx::AutoTune_RxConfirm(&packet);
    assert(packet.applyNonce == 16);
    tx::AutoTune_MaybeApply(16);
    rx::AutoTune_MaybeApply(16);
    assert(rx::activeMask == reduced && tx::activeMask == reduced);
    for (unsigned channel = 0; channel < 80; ++channel)
        assert(FHSSmapChannel(channel) < 77 && FHSSmapChannel(channel) == tx::FHSSchannelRemap[channel]);
    assert(rx::computeAutoMask(AUTOTUNE_RECOVER_MS) == AUTOTUNE_MASK_FULL);
}
#endif

static void testModeSwitches()
{
    reset();
    for (auto value : {CRSF_CHANNEL_VALUE_2000, CRSF_CHANNEL_VALUE_1000})
    {
        ChannelData[6] = value;
        rx::AutoTune_RxUpdate(nowMs - 1);
        assert(!rx::candidate);
        rx::AutoTune_RxUpdate(nowMs);
        OTA_AutoTune_s pkt = {};
        while (!rx::AutoTune_RxGetTelemetry(&pkt))
        {
            OtaNonce += 16;
            assert(OtaNonce != 0);
        }
        assert(pkt.kind == AT_PROPOSE);
        tx::AutoTune_TxReceive(&pkt);
        ++OtaNonce;
        assert(tx::AutoTune_TxGetConfirmation(&pkt));
        tx::AutoTune_TxConfirmationSent();
        rx::AutoTune_RxConfirm(&pkt);
        OtaNonce = pkt.applyNonce;
        rx::AutoTune_MaybeApply(OtaNonce);
        tx::AutoTune_MaybeApply(OtaNonce);
        assert(FHSSremapActive == (value == CRSF_CHANNEL_VALUE_1000));
        checkMaps();
        nowMs += AUTOTUNE_MIN_DWELL_MS;
    }
}

// Drop the first N proposals and confirmations. Start close to nonce wrap.
static void exchange(unsigned dropProposals, unsigned dropAcks, uint8_t denom)
{
    reset(denom);
    sample(0, false);
    sample(4, true);
    rx::AutoTune_RxUpdate(nowMs);
    assert(rx::candidate == (rx::poolMask & ~1U));
    unsigned proposals = 0, acks = 0;
    bool previousTlmUsed = false;
    for (unsigned slot = 0; slot <= 192; ++slot)
    {
        OtaNonce = 208 + slot;
#if defined(ZARNITSA_SLOW_LINK)
        if (OtaNonce % Zarnitsa::hopInterval == 0)
#else
        if (OtaNonce % 4 == 0)
#endif
        {
            rx::AutoTune_MaybeApply(OtaNonce);
            tx::AutoTune_MaybeApply(OtaNonce);
            if (dropAcks < 3)
                checkMaps();
        }
        OTA_AutoTune_s pkt = {};
        if (OtaNonce % denom == 0)
        {
            const bool used = rx::AutoTune_RxGetTelemetry(&pkt);
            assert(!(used && previousTlmUsed));
            previousTlmUsed = used;
            if (used && (pkt.kind != AT_PROPOSE || ++proposals > dropProposals))
                tx::AutoTune_TxReceive(&pkt);
        }
#if !defined(ZARNITSA_SLOW_LINK)
        else
#endif
        if (tx::AutoTune_TxGetConfirmation(&pkt))
        {
            tx::AutoTune_TxConfirmationSent();
            if (++acks > dropAcks)
                rx::AutoTune_RxConfirm(&pkt);
            else
            {
                ++pkt.applyNonce;
                rx::AutoTune_RxConfirm(&pkt); // stale ACK must not count
            }
        }
    }
    assert(proposals && proposals <= 3 && acks <= 3);
    const bool changed = dropProposals < 3 && dropAcks < 3;
    assert(rx::activeMask == (changed ? rx::poolMask & ~1U : rx::poolMask));
    checkMaps(); // lost ACKs repaired by active-map reports
}

static void testReportAndReset()
{
    reset();
    OTA_AutoTune_s pkt = {};
    rx::fillPacket(pkt, rx::poolMask & ~1U, AT_REPORT, 0, 8); // same version, new map
    tx::AutoTune_TxReceive(&pkt);
    tx::AutoTune_MaybeApply(8);
    assert(tx::activeMask == (rx::poolMask & ~1U));
    rx::fillPacket(pkt, rx::poolMask, AT_PROPOSE, 1, 24);
    tx::AutoTune_TxReceive(&pkt);
    assert(tx::AutoTune_TxGetConfirmation(&pkt));
    tx::AutoTune_MaybeApply(24); // LBT prevented transmission
    assert(tx::activeMask != rx::poolMask);
    rx::fillPacket(pkt, rx::poolMask, AT_REPORT, 1, 8);
    tx::AutoTune_TxReceive(&pkt);
    tx::AutoTune_ResetLink();
    tx::AutoTune_MaybeApply(8);
    assert(tx::activeMask != rx::poolMask);
    rx::fillPacket(pkt, 1, AT_REPORT, 1, 8);
    tx::AutoTune_TxReceive(&pkt);
    assert(!tx::pendingValid);
}

static void testCrc()
{
    reset();
    for (auto size : {OTA4_PACKET_SIZE, OTA8_PACKET_SIZE})
    {
        OtaUpdateSerializers(smWideOr8ch, size);
        OTA_Packet_s frame = {};
        frame.std.type = PACKET_TYPE_AUTOTUNE;
        auto &pkt = OtaIsFullRes ? frame.full.autotune.autotune : frame.std.autotune;
        rx::fillPacket(pkt, rx::poolMask, AT_PROPOSE, 15, 24);
        OtaGeneratePacketCrc(&frame);
        auto copy = frame;
        assert(OtaValidatePacketCrc(&copy));
        assert(copy.std.type == PACKET_TYPE_AUTOTUNE);
        ++OtaNonce;
        assert(!OtaValidatePacketCrc(&frame));
    }
}

static void testVolatileBinding()
{
    struct __attribute__((packed)) Stored {
        uint8_t uid[6];
        uint8_t bindStorage:2;
        uint8_t other:6;
    };
    for (const auto mode : {BINDSTORAGE_PERSISTENT, BINDSTORAGE_RETURNABLE,
                            BINDSTORAGE_ADMINISTERED, BINDSTORAGE_VOLATILE})
    {
        Stored stored = {{1, 2, 3, 4, 5, 6}, mode, 42};
        const bool scrub = mode == BINDSTORAGE_VOLATILE;
        assert(VolatileBinding::clearStoredUid(stored) == scrub);
        assert(!VolatileBinding::clearStoredUid(stored));
        assert(stored.other == 42 && stored.bindStorage == mode);
        for (unsigned i = 0; i < sizeof(stored.uid); ++i)
            assert(stored.uid[i] == (scrub ? 0 : i + 1));
    }
}

int main()
{
    testVolatileBinding();
#if defined(ZARNITSA_SLOW_LINK)
    testSlowLink();
    testNoise();
    testFullDomain();
#endif
    testQuality();
    testModeSwitches();
    for (auto denom : {2, 4, 8, 16})
        for (unsigned down = 0; down <= 3; ++down)
            for (unsigned up = 0; up <= 3; ++up)
                exchange(down, up, denom);
    testReportAndReset();
    testCrc();
    puts("AUTO_TUNE: 64 loss scenarios, FHSS, link reset and both OTA sizes passed");
}
