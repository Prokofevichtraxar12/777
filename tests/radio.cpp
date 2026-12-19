// Two independent firmware instances, one simulated clock and RF domain.
// Build via tests/radio.sh. No Arduino framework or connected boards needed.
#include <cassert>
#include "autotune.h"
#include "FHSS.h"
#include "common.h"
#include "device.h"
#include "logging.h"
#include "SX1280_Regs.h"
#include "SX1280_signal.h"
#if defined(ZARNITSA_SLOW_LINK)
#include "../firmware/lib/CONFIG/volatile_binding.h"
#define RADIO_SNR_SCALE 4 // SX1280.h is not included in the native driver stub
#include "zarnitsa_profiles.h"
#include "zarnitsa_trace.h"
#include <string>
#endif

static uint32_t nowMs;
Stream *BackpackOrLogStrm = &Serial;
connectionState_e connectionState = connected;
bool InBindingMode = false, connectionHasModelMatch = true, teamraceHasModelMatch = true;
uint8_t ExpressLRS_currTlmDenom;
uint32_t ChannelData[CRSF_NUM_CHANNELS];
#if defined(ZARNITSA_SLOW_LINK)
constexpr fhss_config_t domain = {"Zarnitsa", FREQ_HZ_TO_REG_VAL(Zarnitsa::firstHz),
    FREQ_HZ_TO_REG_VAL(Zarnitsa::lastHz), Zarnitsa::channels, Zarnitsa::centerHz};
#else
constexpr fhss_config_t domain = {"ISM2G4", FREQ_HZ_TO_REG_VAL(2400400000),
                                  FREQ_HZ_TO_REG_VAL(2479400000), 80, 2440000000};
#endif
const fhss_config_t *FHSSconfig = &domain;
const fhss_config_t *FHSSconfigDualBand = nullptr;
int32_t FreqCorrection;
uint32_t freq_spread_DualBand;
uint_fast8_t sync_channel_DualBand;
uint16_t secondaryBandCount;
uint8_t FHSSsequence_DualBand[FHSS_SEQUENCE_LEN];
uint32_t freq_spread = (domain.freq_stop - domain.freq_start) * FREQ_SPREAD_SCALE / (domain.freq_count - 1);
uint_fast8_t sync_channel = domain.freq_count / 2;
volatile uint8_t FHSSptr;
uint8_t FHSSsequence[FHSS_SEQUENCE_LEN], FHSSchannelRemap[FHSS_SEQUENCE_LEN];
bool FHSSremapActive, FHSSusePrimaryFreqBand = true, FHSSuseDualBand = false;
uint16_t primaryBandCount;
bool FHSSprobeActive, FHSSprobeSlot[FHSS_SEQUENCE_LEN];
#if defined(ZARNITSA_BASE_TLM)
bool FHSStelemetryBaseActive;
uint8_t FHSStelemetryChannel[Zarnitsa::channels];
#endif

#if defined(ZARNITSA_SLOW_LINK) && !defined(CUSTOM_FREQ2)
#define ZARNITSA_RADIO_OPTIONS
static bool useSaved;
static bool ZarnitsaGetRadioOverride(uint16_t *values)
{
    if (!useSaved)
        return false;
    const uint16_t saved[] = {0, 2400, 2480, 0, 0, 2400, domain.freq_count == 96 ? 2480 : 2430};
    memcpy(values, saved, sizeof(saved));
    return true;
}
#endif

namespace rx {
unsigned long millis() { return nowMs; }
#define TARGET_RX 1
#include "autotune.cpp"
#undef TARGET_RX
}
namespace tx {
bool FHSSremapActive;
bool FHSSprobeActive, FHSSprobeSlot[FHSS_SEQUENCE_LEN];
uint8_t FHSSchannelRemap[FHSS_SEQUENCE_LEN];
#if defined(ZARNITSA_BASE_TLM)
bool FHSStelemetryBaseActive;
uint8_t FHSStelemetryChannel[Zarnitsa::channels];
#endif
#define TARGET_TX 1
#include "autotune.cpp"
#undef TARGET_TX
}

static void seedGrid()
{
    FHSSptr = 0;
#if defined(ZARNITSA_SLOW_LINK)
    Zarnitsa::buildSequence(0x12345678, FHSSsequence);
    primaryBandCount = Zarnitsa::sequenceLength;
#else
    primaryBandCount = FHSS_SEQUENCE_LEN / domain.freq_count * domain.freq_count;
    for (unsigned i = 0; i < primaryBandCount; ++i)
        FHSSsequence[i] = (i * 13 + sync_channel) % domain.freq_count;
#endif
}

#if defined(ZARNITSA_SLOW_LINK)
static void testPairRestore()
{
    struct Record
    {
        uint8_t uid[UID_LEN];
        uint8_t bindStorage:2;
        uint8_t other:6;
    };
    for (auto mode : {BINDSTORAGE_PERSISTENT, BINDSTORAGE_VOLATILE,
                      BINDSTORAGE_RETURNABLE, BINDSTORAGE_ADMINISTERED})
    {
        const Record live = {{1,2,3,4,5,6}, mode, 42};
        Record stored = live;
        const bool scrub = mode == BINDSTORAGE_VOLATILE;
        assert(VolatileBinding::clearStoredUid(stored) == scrub);
        assert(!VolatileBinding::clearStoredUid(stored));
        assert(stored.other == 42 && stored.bindStorage == mode);
        for (unsigned i = 0; i < UID_LEN; ++i)
            assert(stored.uid[i] == (scrub ? 0 : live.uid[i]));
    }

    OTA_Packet_s packet{};
    packet.std.type = PACKET_TYPE_DATA;
    packet.std.data_ul.packageIndex = 1;
    uint8_t request[5];
    Zarnitsa::makeRestoreRequest(request);
    auto &payload = packet.std.data_ul.payload;
    static_assert(sizeof(payload) == sizeof(request), "One bind packet");
    memcpy(payload, request, sizeof(request));
    OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
    OtaCrcInitializer = OTA_VERSION_ID;
    OtaGeneratePacketCrc(&packet);
    assert(OtaValidatePacketCrc(&packet));
    assert(Zarnitsa::restoreRequested(payload, sizeof(payload), true));
    assert(!Zarnitsa::restoreRequested(payload, sizeof(payload), false));
    assert(!Zarnitsa::restoreRequested(payload, sizeof(payload) - 1, true));
    payload[4]--;
    assert(!Zarnitsa::restoreRequested(payload, sizeof(payload), true));
    const uint8_t legacy[] = {9, 3, 4, 5, 6};
    assert(!Zarnitsa::restoreRequested(legacy, sizeof(legacy), true));
}

static void testPairOrder()
{
    using namespace Zarnitsa;
    uint8_t a[sequenceLength], b[sequenceLength];
    for (uint32_t seed = 0; seed < 1024; ++seed)
    {
        buildSequence(seed, a);
        buildSequence(seed ^ 0x80000000U, b);
        assert(memcmp(a, b, sizeof(a)) != 0); // old generator discarded bit 31
        buildSequence(seed, b);
        assert(!memcmp(a, b, sizeof(a)));
        assert(memcmp(a, a + expanded, expanded) != 0);
        for (unsigned start : {0U, expanded})
        {
            bool seen[channels] = {};
            unsigned count = 0;
            for (unsigned i = 0; i < expanded; ++i)
            {
                const auto ch = a[start + i];
                assert(ch < channels);
                if (i % (group + 1) == 0)
                    assert(ch == sync_channel);
                else
                {
                    assert(ch != sync_channel && !seen[ch]);
                    seen[ch] = true;
                    ++count;
                }
            }
            assert(count == channels - 1);
        }
    }
}
#endif

static void reset(uint8_t denom = 16, bool startInAuto = true)
{
    seedGrid();
    nowMs = 0;
    OtaNonce = 0;
    ExpressLRS_currTlmDenom = denom;
    ChannelData[6] = CRSF_CHANNEL_VALUE_MID;
    rx::AutoTune_Init();
    tx::AutoTune_Init();
    // During a flash write the slot timer advances without SPI. Retuning
    // at handoff must resolve exactly the normal hop, without advancing it.
    for (unsigned i = 0; i < primaryBandCount; ++i)
    {
        FHSSsetCurrIndex(i);
        const auto expected = FHSSgetNextFreq();
        FHSSsetCurrIndex(i);
        FHSSsetCurrIndex(FHSSgetCurrIndex() + 1);
        assert(FHSSgetCurrFreq() == expected);
        assert(FHSSgetCurrIndex() == (i + 1) % primaryBandCount);
    }
    if (startInAuto)
    {
        // Quality and loss tests begin after the first manual -> AUTO switch.
        rx::installMap(rx::poolMask);
        tx::installMap(tx::poolMask);
    }
    nowMs = AUTOTUNE_MIN_DWELL_MS;
}

#if defined(CUSTOM_FREQ2)
static void checkBands(unsigned mode)
{
    assert(!FHSSprobeActive && !tx::FHSSprobeActive && rx::activeMask == tx::activeMask);
    unsigned n = 0;
    for (FHSSptr = 0; FHSSptr < primaryBandCount; ++FHSSptr)
    {
        const auto ch = FHSSgetCurrChannel();
        assert(ch == tx::FHSSchannelRemap[FHSSptr]);
        assert(FHSSgetCurrChannel(true) == ch && FHSSgetCurrFreq(true) == FHSSgetCurrFreq());
        if (FHSSonSyncChannel())
        {
            assert(ch == sync_channel);
            continue;
        }
        const unsigned band = mode == 1 ? (n & 1) : mode / 2;
        assert(ch != sync_channel);
        assert(rx::channelHz(ch) >= rx::autoTuneConfig.freqMin[band] * 1000000UL);
        assert(rx::channelHz(ch) < rx::autoTuneConfig.freqMax[band] * 1000000UL);
        ++n;
    }
    assert(n == 2 * (domain.freq_count - 1));
    FHSSptr = primaryBandCount - 1;
    assert(FHSSgetNextFreq() == FHSSgetInitialFreq());
}

static void checkBandReseed(unsigned mode)
{
    uint8_t before[FHSS_SEQUENCE_LEN];
    memcpy(before, FHSSchannelRemap, primaryBandCount);
    const uint32_t mask = rx::activeMask;
    // Reverse the order of data hops while keeping the SYNC positions.
    unsigned left = 0, right = primaryBandCount / 2 - 1;
    while (left < right)
    {
        if (FHSSsequence[left] == sync_channel)
            ++left;
        else if (FHSSsequence[right] == sync_channel)
            --right;
        else
            std::swap(FHSSsequence[left++], FHSSsequence[right--]);
    }
    rx::AutoTune_SequenceChanged();
    tx::AutoTune_SequenceChanged();
    assert(rx::activeMask == mask && memcmp(before, FHSSchannelRemap, primaryBandCount));
    checkBands(mode);
    seedGrid();
    rx::AutoTune_SequenceChanged();
    tx::AutoTune_SequenceChanged();
    assert(!memcmp(before, FHSSchannelRemap, primaryBandCount));
    checkBands(mode);
}

int main()
{
    testPairRestore();
    testPairOrder();
    reset(4, false);
    checkBands(1);
    checkBandReseed(1);
    ChannelData[6] = CRSF_CHANNEL_VALUE_UNSET;
    rx::AutoTune_RxUpdate(nowMs);
    assert(!rx::candidate);
    OTA_AutoTune_s pkt{};
    rx::fillPacket(pkt, rx::poolMask & ~1U, AT_PROPOSE, 1, 24);
    tx::AutoTune_TxReceive(&pkt);
    assert(!tx::AutoTune_TxPending());
    for (unsigned mode : {0, 2, 1})
    {
        ChannelData[6] = mode == 0 ? CRSF_CHANNEL_VALUE_1000 :
                         mode == 2 ? CRSF_CHANNEL_VALUE_2000 : CRSF_CHANNEL_VALUE_MID;
        nowMs += AUTOTUNE_MIN_DWELL_MS;
        OtaNonce = 248;
        rx::AutoTune_RxUpdate(nowMs);
        if (!rx::bandChannel)
        {
            assert(!rx::candidate);
            checkBands(1);
            continue;
        }
        assert(rx::candidate);
        assert(!rx::AutoTune_RxGetTelemetry(&pkt));
        assert(rx::AutoTune_RxGetTelemetry(&pkt) && pkt.kind == AT_PROPOSE && !pkt.blocked);
        tx::AutoTune_TxReceive(&pkt);
        ++OtaNonce;
        assert(tx::AutoTune_TxGetConfirmation(&pkt));
        tx::AutoTune_TxConfirmationSent();
        rx::AutoTune_RxConfirm(&pkt);
        rx::AutoTune_MaybeApply(14);
        tx::AutoTune_MaybeApply(14);
        assert(tx::AutoTune_TxPending());
        rx::AutoTune_MaybeApply(16);
        tx::AutoTune_MaybeApply(16);
        checkBands(mode);
        checkBandReseed(mode);
    }
    ChannelData[6] = CRSF_CHANNEL_VALUE_2000;
    nowMs += AUTOTUNE_MIN_DWELL_MS;
    ExpressLRS_currTlmDenom = 32;
    rx::AutoTune_RxUpdate(nowMs);
    assert(!rx::candidate);
    checkBands(1);
    if (rx::bandChannel)
    {
        // A sent confirmation may never reach RX. It must keep alternating;
        // a subsequent report of that actual map repairs TX at the next boundary.
        ExpressLRS_currTlmDenom = 4;
        rx::AutoTune_RxUpdate(nowMs);
        OtaNonce = 32;
        assert(!rx::AutoTune_RxGetTelemetry(&pkt));
        assert(rx::AutoTune_RxGetTelemetry(&pkt) && pkt.kind == AT_PROPOSE);
        tx::AutoTune_TxReceive(&pkt);
        ++OtaNonce;
        assert(tx::AutoTune_TxGetConfirmation(&pkt));
        tx::AutoTune_TxConfirmationSent();
        OtaNonce = pkt.applyNonce;
        rx::AutoTune_MaybeApply(OtaNonce);
        tx::AutoTune_MaybeApply(OtaNonce);
        assert(rx::activeMask == rx::poolMask && rx::activeMask != tx::activeMask);
        assert(!rx::AutoTune_RxGetTelemetry(&pkt));
        assert(rx::AutoTune_RxGetTelemetry(&pkt) && pkt.kind == AT_REPORT);
        tx::AutoTune_TxReceive(&pkt);
        tx::AutoTune_MaybeApply(pkt.applyNonce);
        checkBands(1);
    }
    puts("CUSTOM_FREQ2: alternating, locks, SYNC, telemetry and wrap passed");
}
#else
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
    assert(FHSSprobeActive == tx::FHSSprobeActive);
    assert(!memcmp(FHSSprobeSlot, tx::FHSSprobeSlot, primaryBandCount));
    for (unsigned ch = 0; ch < domain.freq_count; ++ch)
    {
        const unsigned actual = FHSSmapChannel(ch);
        assert(actual == (tx::FHSSremapActive ? tx::FHSSchannelRemap[ch] : ch));
        assert(actual < domain.freq_count);
        if (FHSSremapActive && rx::activeMask != AUTOTUNE_BASE)
            assert(actual == sync_channel || actual < 42 || actual >= 57);
    }
    assert(FHSSmapChannel(sync_channel) == sync_channel);
}

static void testSessionReseed()
{
    reset();
    const uint32_t mask = rx::poolMask & ~1U;
    rx::installMap(mask);
    tx::installMap(mask);
    // A new session shuffles physical hops, not the active exclusions.
    unsigned probe = 0;
    while (probe < primaryBandCount && !FHSSprobeSlot[probe])
        ++probe;
    assert(probe < primaryBandCount);
    std::swap(FHSSsequence[probe], FHSSsequence[0]);
    rx::AutoTune_SequenceChanged();
    tx::AutoTune_SequenceChanged();
    assert(!FHSSprobeSlot[probe] && rx::activeMask == mask);
    checkMaps();
    seedGrid();
    rx::AutoTune_SequenceChanged();
    tx::AutoTune_SequenceChanged();
    assert(FHSSprobeSlot[probe]);
    checkMaps();
}

// Follow the hop table at the real samples-per-hop cadence. Do not credit
// an entire recovery window to a single visit to the excluded sub-band.
static unsigned probeCycle(uint8_t sb, bool good)
{
    unsigned probes = 0;
    for (FHSSptr = 0; FHSSptr < primaryBandCount; ++FHSSptr)
    {
        const auto ch = FHSSgetCurrChannel();
        assert(rx::inPool[ch]);
        const bool probe = rx::chSubBand[ch] == sb;
        probes += probe;
#if defined(ZARNITSA_SLOW_LINK)
        for (unsigned i = 0; i < Zarnitsa::hopInterval; ++i)
        {
            rx::AutoTune_RxNoise(probe && !good ? -70 : -104);
            rx::AutoTune_RxSlot(!probe || good, false);
        }
#else
        for (unsigned i = 0; i < 4; ++i)
            rx::AutoTune_RxSlot(!probe || good, false);
#endif
    }
    FHSSptr = 0;
    return probes;
}

static void testQuality()
{
    reset();
    checkMaps();
    sample(0, false, true);
    assert(rx::sbSamples[0] == 0);
    sample(0, false);
    sample(5, false);
    assert(rx::computeAutoMask(nowMs) == rx::poolMask); // no healthy reference
    sample(9, true);
    sample(sync_channel, false);
    assert(rx::computeAutoMask(nowMs) == (rx::poolMask & ~1U));
    rx::installMap(rx::poolMask & ~3U);
    sample(0, true);
    assert(rx::sbSamples[0] == AUTOTUNE_MIN_SAMPLES); // remapped slots count elsewhere
    assert(rx::computeAutoMask(30000) == (rx::poolMask & ~3U)); // time alone is not recovery
    assert(rx::sbSamples[2] == 2 * AUTOTUNE_MIN_SAMPLES);
    seedGrid();
    for (int cycle = 0; cycle < 6; ++cycle)
        assert(probeCycle(0, true) == 1);
    assert(rx::computeAutoMask(60000) == (rx::poolMask & ~2U));
    rx::installMap(rx::syncBit | 7U);
    assert(rx::computeAutoMask(61000) == (rx::syncBit | 7U));
    ChannelData[6] = CRSF_CHANNEL_VALUE_UNSET;
    assert(rx::currentMode() == rx::atModeOff);
    for (uint8_t denom : {1, 32, 64, 128})
    {
        reset(denom);
        sample(0, false);
        sample(5, true);
        rx::AutoTune_RxUpdate(nowMs);
        assert(!rx::candidate);
    }
}

#if defined(ZARNITSA_SLOW_LINK)
static void testWideService()
{
    reset(2);
    OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
    uint32_t sticks[CRSF_NUM_CHANNELS] = {};
    for (auto &ch : sticks)
        ch = CRSF_CHANNEL_VALUE_1000;

    // Start at every phase of the two Wide sweeps and hop sequence. Fill
    // all available service turns, even charging SYNC on every rendezvous.
    for (unsigned start = 224; start < 256; start += 2)
    for (unsigned hop = 0; hop < Zarnitsa::expanded; ++hop)
    for (bool acquiring : {false, true})
    for (bool initialService : {false, true})
    {
        OtaResetChannelDataComplete();
        for (auto &ch : ChannelData)
            ch = CRSF_CHANNEL_VALUE_UNSET;
        bool service = initialService;
        OtaNonce = start;
        tx::AutoTune_ResetLink();
        OTA_AutoTune_s packet{};
        rx::fillPacket(packet, rx::poolMask, AT_PROPOSE, 1, AUTOTUNE_APPLY_DELAY);
        tx::AutoTune_TxReceive(&packet);
        unsigned confirmations = 0;
        // Even slots belong to telemetry. A reserved SYNC may delay a
        // switch by one additional pair of sweeps during acquisition.
        for (unsigned slot = 1; slot < (acquiring ? 64U : 32U); slot += 2)
        {
            OtaNonce = start + slot;
            FHSSsetCurrIndex((hop + slot / 2) % primaryBandCount);
            const bool sync = FHSSonSyncChannel();
            const bool reserve = acquiring && FHSSsequence[(FHSSptr + 1) % primaryBandCount] == sync_channel;
            assert(!Zarnitsa::reserveWideRc(OtaNonce, 2, false, false));
            assert(!Zarnitsa::reserveWideRc(OtaNonce, 4, true, false));
            if (reserve || Zarnitsa::reserveWideRc(OtaNonce, 2, true, acquiring && sync))
                service = false;
            if (acquiring && sync && slot > 1)
                assert(service);
            if (service)
            {
                if (!sync && tx::AutoTune_TxGetConfirmation(&packet))
                {
                    assert(slot < AUTOTUNE_APPLY_DELAY);
                    tx::AutoTune_TxConfirmationSent();
                    ++confirmations;
                }
                service = false; // SYNC, map ACK, or ordinary queued DATA
                continue;
            }
            OTA_Packet_s frame{};
            OtaPackChannelData(&frame, sticks, false);
            OtaUnpackChannelData(&frame, ChannelData);
            service = true;
        }
        assert(OtaIsChannelDataComplete(ChannelData));
        if (!acquiring)
            assert(confirmations >= 2);
    }
}

static void testModelRate()
{
    using namespace Zarnitsa;
    // The main loop must remain able to service TX_DONE while Bind waits.
    BindRequest bindRequest;
    bindRequest.request();
    assert(!bindRequest.take(true, false) && bindRequest.pending());
    assert(bindRequest.take(true, true) && !bindRequest.pending());
    assert(!bindRequest.take(true, true));
    bindRequest.request();
    assert(!bindRequest.take(false, false)); // ARM while radio is busy
    assert(!bindRequest.take(true, true));
    bindRequest.request();
    bindRequest.cancel(); // handset disconnected
    assert(!bindRequest.take(true, true));

    uint8_t live = 0;
    int rtc = 17;
    ModelRate rate;
    assert(selectModel(rtc, 64, false, live) && live == 17);
    assert(selectModel(5, 64, false, live, &rtc) && live == 5 && rtc == 5);
    assert(!selectModel(6, 64, true, live, &rtc));
    assert(!selectModel(64, 64, false, live, &rtc));
    assert(live == 5 && rtc == 5);

    // No downlink is needed to start on the selected model's saved SF.
    assert(rate.startup());
    uint8_t active = rate.forCommit(2, defaultRate);
    assert(active == 2);
    rate.onDownlink();
    assert(!rate.startup());
    // Switching models, then losing telemetry and committing an unrelated
    // setting must not release the new model's SF. Only cleared TX_DONE can.
    assert(selectModel(6, 64, false, live, &rtc));
    assert(rate.forCommit(1, active) == active);
    RateRequest request;
    assert(request.select(1, true, false, 0) && request.startPoll(1));
    assert(request.take(false, false, true) == rateCount);
    assert(rate.forCommit(1, active) == active);
    assert(request.select(1, true, false, 8) && request.startPoll(9));
    request.confirm(9, 12);
    request.announced(1);
    active = request.take(true, false, true);
    assert(active == 1 && rate.forCommit(2, active) == 1);
}

static void testRateSelection()
{
    using namespace Zarnitsa;
    const uint8_t luaRates[] = {RATE_ZARNITSA_7HZ, RATE_ZARNITSA_14HZ, RATE_ZARNITSA_24HZ, RATE_ZARNITSA_44HZ, RATE_ZARNITSA_3HZ};
    const uint8_t rfRates[] = {RATE_ZARNITSA_24HZ, RATE_ZARNITSA_14HZ, RATE_ZARNITSA_7HZ, RATE_ZARNITSA_44HZ, RATE_ZARNITSA_3HZ};
    assert(reverseRate(5) == rateCount && reverseRate(255) == rateCount);
    OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
    for (uint8_t current = 0; current < rateCount; ++current)
    for (uint8_t choice = 0; choice < rateCount; ++choice)
    {
        const uint8_t index = reverseRate(choice);
        assert(rfRates[index] == luaRates[choice] && reverseRate(index) == choice);
        if (index == current)
            continue;
        reset(4);
        RateRequest request;
        assert(!request.select(index, false, false, OtaNonce)); // no matching link
        assert(!request.select(index, true, true, OtaNonce));
        assert(request.select(index, true, false, OtaNonce));
        assert(request.startPoll(1));
        request.confirm(1, 4);
        request.cancel(); // ARM before TX_DONE
        request.announced(index);
        assert(request.take(true, false, true) == rateCount);
        for (bool armed : {true, false})
        {
            assert(request.select(index, true, false, OtaNonce));
            assert(request.startPoll(1));
            request.confirm(1, 4);
            request.announced(index);
            assert(request.take(armed, armed, false) == rateCount); // ARM or lost link
            assert(request.take(true, false, true) == rateCount); // no delayed change
        }

        // Queue a rate while both ends are waiting to apply a frequency map.
        sample(0, false);
        sample(5, true);
        rx::AutoTune_RxUpdate(nowMs);
        OTA_AutoTune_s map = {};
        assert(!rx::AutoTune_RxGetTelemetry(&map));
        assert(rx::AutoTune_RxGetTelemetry(&map));
        tx::AutoTune_TxReceive(&map);
        assert(request.select(index, true, false, OtaNonce));
        assert(request.waiting(tx::AutoTune_TxPending()) == rateCount);
        assert(tx::AutoTune_TxGetConfirmation(&map));
        tx::AutoTune_TxConfirmationSent();
        rx::AutoTune_RxConfirm(&map);
        OtaNonce = map.applyNonce;
        tx::AutoTune_MaybeApply(OtaNonce);
        rx::AutoTune_MaybeApply(OtaNonce);
        checkMaps();
        assert(request.waiting(false) == rateCount); // no receiver clearance yet
        OTA_Packet_s poll = {};
        poll.std.type = PACKET_TYPE_SYNC;
        poll.std.sync.nonce = ++OtaNonce;
        poll.std.sync.rfRateEnum = rfRates[current];
        poll.std.sync.ratePoll = request.startPoll(OtaNonce);
        OtaGeneratePacketCrc(&poll);
        assert(OtaValidatePacketCrc(&poll) && poll.std.sync.ratePoll);
        RateReadiness receiver;
        receiver.poll(poll.std.sync.nonce);
        OTA_Packet_s reply = {};
        reply.std.type = PACKET_TYPE_AUTOTUNE;
        reply.std.autotune.kind = rateReadyKind;
        receiver.receivedRC(false, true);
        OtaNonce += 3;
        assert(receiver.reply(OtaNonce, reply.std.autotune.applyNonce));
        OtaGeneratePacketCrc(&reply);
        assert(OtaValidatePacketCrc(&reply) && reply.std.autotune.kind == rateReadyKind);
        request.confirm(reply.std.autotune.applyNonce, OtaNonce);
        assert(request.waiting(true) == rateCount);
        assert(request.waiting(tx::AutoTune_TxPending()) == index);
        assert(request.take(true, false, true) == rateCount); // no TX_DONE yet
        OTA_Packet_s sync = {};
        sync.std.type = PACKET_TYPE_SYNC;
        sync.std.sync.rfRateEnum = rfRates[index];
        OtaGeneratePacketCrc(&sync);
        request.announced(index);
        assert(request.take(true, false, false) == rateCount); // reply window
        assert(request.take(true, false, true) == index);
        assert(request.take(true, false, true) == rateCount);
        OtaNonce = 0;
        assert(OtaValidatePacketCrc(&sync) && sync.std.sync.rfRateEnum == luaRates[choice]);
        tx::AutoTune_ResetLink();
        rx::AutoTune_ResetLink();
        assert(rx::activeMask == (rx::poolMask & ~1U) && !rx::candidate && !rx::sbSamples[0]);
        checkMaps();
    }
}

static void testMissedDisarm()
{
    using namespace Zarnitsa;
    for (uint8_t oldRatio : {2, 4, 8, 16})
    for (uint8_t ratio : {2, 4, 8, 16})
    for (unsigned start = 0; start < 256; ++start)
    {
        RatioRecovery recovery;
        recovery.changed(oldRatio, ratio); // RX missed the first SYNC
        assert(recovery.pending() == (ratio > oldRatio));
        if (!recovery.pending())
            continue;
        RateReadiness receiver;
        unsigned attempts = 0;
        uint8_t echo;
        bool maySend = false;
        for (unsigned i = 1; i < 160 && recovery.pending(); ++i)
        {
            const uint8_t nonce = start + i;
            if (nonce % ratio == 0)
            {
                if (receiver.reply(nonce, echo) && attempts >= 3) // drop first echo too
                {
                    recovery.confirm(echo + 1, nonce);
                    assert(recovery.pending());
                    recovery.confirm(echo, nonce);
                }
                continue;
            }
            if (maySend && recovery.due(nonce, ratio))
            {
                assert(nonce % oldRatio && nonce % 2);
                recovery.poll(nonce);
                if (++attempts > 1) receiver.poll(nonce); // drop first retry
                maySend = false;
            }
            else if (maySend && serviceSlot(nonce, ratio))
                maySend = false;
            else
            {
                maySend = true;
                receiver.receivedRC(false, true);
            }
        }
        assert(attempts == 3 && !recovery.pending());
    }
    assert(!handsetReady(0, 50000)); // no handset frame yet
    assert(handsetReady(1, 1000001) && !handsetReady(1, 1000002));
    assert(handsetReady(UINT32_MAX - 49, 50)); // micros() wrapped
    for (uint8_t denom : {2, 4, 8, 16})
    for (unsigned start = 224; start <= 255; ++start)
    {
        RateRequest request;
        RateReadiness receiver;
        uint8_t echo = 0;
        assert(request.select(1, true, false, start));
        assert(request.startPoll(start));
        receiver.receivedRC(false, true); // stale DISARM before the poll
        receiver.poll(start);
        request.announced(1); // a TX_DONE without clearance must not release a rate
        for (int elapsed = 1; elapsed <= pollWindow; ++elapsed)
        {
            const uint8_t now = start + elapsed;
            request.expire(now);
            if (now % denom == 0)
            {
                assert(!receiver.reply(now, echo)); // every post-poll DISARM was lost
                request.confirm(start - 1, now); // old reply
            }
            assert(request.waiting(false) == rateCount);
            assert(request.take(true, false, true) == rateCount);
        }
        assert(request.expired() && !request.pending());
        request.confirm(start, start + pollWindow);
        assert(request.expired());

        const uint8_t retry = start + pollWindow + 1;
        assert(request.select(1, true, false, retry));
        assert(request.startPoll(retry));
        receiver.poll(retry);
        receiver.receivedRC(false, false); // channels incomplete / model mismatch
        assert(!receiver.reply(retry + 2, echo));
        receiver.receivedRC(true, true);
        receiver.receivedRC(false, true);
        assert(!receiver.reply(retry + 4, echo)); // ARM invalidates even after DISARM
        request.cancel();
        request.confirm(retry, retry + 4);
        assert(!request.pending());

        assert(request.select(2, true, false, retry));
        assert(request.startPoll(retry));
        receiver.poll(retry);
        receiver.receivedRC(false, true);
        assert(receiver.reply(retry + 4, echo) && echo == retry);
        assert(!receiver.reply(retry + 8, echo));
        request.expire(retry + pollWindow); // reply lost
        assert(request.expired() && request.waiting(false) == rateCount);

        // Downlink disabled or busy for an entire nonce cycle. A second
        // poll with the same nonce is lost: no old authorization can reply.
        receiver.poll(retry);
        receiver.receivedRC(false, true);
        for (unsigned slot = 1; slot <= 256; ++slot)
            receiver.expire(retry + slot);
        receiver.receivedRC(false, true);
        assert(!receiver.reply(retry + denom, echo));
    }
}

// Trace the actual 8-byte codecs. Start just after a low CH7 sample,
// change only CH7, and observe when RX sees it. These are example gaps,
// not upper bounds on end-to-end latency or a model of the radio channel.
static unsigned ch7Gap(OtaSwitchMode_e mode, unsigned serviceSlot)
{
    reset(4);
    OtaUpdateSerializers(mode, OTA4_PACKET_SIZE);
    OtaSetHybrid8NextSwitchIndex(1);
    uint32_t sticks[CRSF_NUM_CHANNELS] = {};
    for (auto &ch : sticks)
        ch = CRSF_CHANNEL_VALUE_1000;
    for (unsigned slot = 1; slot <= 64; ++slot)
    {
        if (slot % 4 == 0 || slot == serviceSlot)
            continue;
        OtaNonce = slot;
        OTA_Packet_s frame = {};
        OtaPackChannelData(&frame, sticks, false);
        OtaGeneratePacketCrc(&frame);
        assert(OtaValidatePacketCrc(&frame));
        OtaUnpackChannelData(&frame, ChannelData);
        if (slot == 1)
        {
            assert(ChannelData[6] < CRSF_CHANNEL_VALUE_MID);
            sticks[6] = CRSF_CHANNEL_VALUE_2000;
        }
        else if (ChannelData[6] > CRSF_CHANNEL_VALUE_MID)
            return slot - 1;
    }
    return 0;
}

// Exercise every requested position/mapping the bench can record against
// the actual serializers, including service gaps and the full nonce wrap.
static void testBenchChannels()
{
    const uint32_t positions[] = {CRSF_CHANNEL_VALUE_1000, CRSF_CHANNEL_VALUE_MID, CRSF_CHANNEL_VALUE_2000};
    for (auto mode : {smWideOr8ch, smHybridOr16ch})
    for (uint8_t denom : {2, 4, 8, 16})
    for (unsigned selected = 5; selected < 12; ++selected)
    {
        reset(denom);
        OtaUpdateSerializers(mode, OTA4_PACKET_SIZE);
        OtaSetHybrid8NextSwitchIndex(0);
        uint32_t input[CRSF_NUM_CHANNELS] = {};
        for (auto &value : input)
            value = CRSF_CHANNEL_VALUE_1000;
        for (auto &value : ChannelData)
            value = CRSF_CHANNEL_VALUE_UNSET;
        unsigned count = 0, last = 0, previous = 0, longest = 0, lost = 0;
        bool maySend = true;
        for (unsigned slot = 0; slot < 512; ++slot)
        {
            OtaNonce = slot;
            if (OtaNonce % denom == 0)
                continue;
            if (maySend && Zarnitsa::serviceSlot(OtaNonce, denom) &&
                !Zarnitsa::reserveWideRc(OtaNonce, denom, mode == smWideOr8ch, false))
            {
                maySend = false;
                continue;
            }
            maySend = true;
            OTA_Packet_s frame = {};
            OtaPackChannelData(&frame, input, false);
            OtaGeneratePacketCrc(&frame);
            assert(OtaValidatePacketCrc(&frame));
            otaChannelAges.seen = 0;
            OtaUnpackChannelData(&frame, ChannelData);
            for (unsigned ch = 5; ch < 12; ++ch)
                if (ch != selected && ChannelData[ch] != CRSF_CHANNEL_VALUE_UNSET)
                    assert(ChannelData[ch] < CRSF_CHANNEL_VALUE_MID - 300);
            if (!(otaChannelAges.seen & (1U << (selected - 4))))
                continue;
            assert(abs(int(ChannelData[selected]) - int(input[selected])) < 150);
            if (count && last < 256 && slot - last > longest)
                longest = slot - last;
            if (count > 1 && previous < 256 && slot - previous > lost)
                lost = slot - previous;
            previous = last;
            last = slot;
            input[selected] = positions[++count % 3];
        }
        assert(count >= 3 && lost > longest);
        if (mode == smWideOr8ch && denom == 4 && selected == 6)
            assert(longest == 16 && lost == 32);
    }
    OtaResetChannelDataComplete();
}

static std::string streamTrace(const Zarnitsa::Trace &log, size_t chunk)
{
    Zarnitsa::TraceStream stream(log, "RX");
    std::string json;
    uint8_t out[1024];
    while (auto size = stream(out, chunk, json.size()))
    {
        assert(size <= chunk && json.size() < 16000);
        json.append(reinterpret_cast<char *>(out), size);
    }
    return json;
}

static void testSlowLink()
{
    using namespace Zarnitsa;
    // A write may finish before the next tick, span a wrap, or get another
    // tick while the main loop is replaying a batch or tuning the synthesizer.
    CommitSlots paused;
    for (uint8_t start : {0, 1, 254, 255})
    {
        paused.reset(start);
        assert(paused.take() == 0);
        unsigned traced = start;
        uint8_t replayed = start;
        for (unsigned count : {1, 2, 40, 256, 513})
        {
            for (unsigned i = 0; i < count; ++i)
                assert(paused.tick() == uint8_t(++traced));
            const auto batch = paused.take();
            assert(batch == count);
            assert(paused.tick() == uint8_t(++traced));
            replayed += batch;
            assert(paused.take() == 1);
            assert(++replayed == uint8_t(traced));
            assert(paused.take() == 0);
        }
        paused.tick();
        paused.reset(0); // a waveform change starts at the new initial frequency
        assert(paused.take() == 0 && paused.tick() == 1);
    }
    struct RegisterBus
    {
        uint8_t registers[2] = {0x15, 0x2a};
        unsigned writes = 0;
        uint8_t ReadRegister(uint16_t address, int radio)
        {
            assert(address == 0x891);
            return registers[radio];
        }
        void WriteRegister(uint16_t address, uint8_t value, int radio)
        {
            assert(address == 0x891);
            if (++writes == 2) registers[radio] = value; // drop first write
        }
    } bus;
    assert(sx1280HighSensitivity(bus, 0) && bus.registers[0] == 0xd5);
    assert(!sx1280HighSensitivity(bus, 1) && bus.registers[1] == 0x2a);
    for (int raw = 0; raw <= 255; ++raw)
        for (int snr = -128; snr <= 127; ++snr)
            assert(sx1280PacketRssi(raw, snr) == std::max(-127, -raw / 2 + std::min(0, snr / 4)));
    Trace log = {};
    assert(streamTrace(log, 1).find("\"events\":[]}") != std::string::npos);
    for (unsigned i = 0; i <= 256; ++i)
        log.record(i, uint8_t(i), periodUs(14), 4, rc, 0, -128, traceAge(i));
    const auto json = streamTrace(log, 1024);
    assert(json == streamTrace(log, 1) && json == streamTrace(log, 47));
    assert(json.find("\"total\":257,\"events\":[[1,1,14,4,1,0,-128,1],") != std::string::npos);
    assert(json.find(",[256,0,14,4,1,0,-128,256]]}") != std::string::npos);
    assert(traceAge(UINT32_MAX) == 65534 && traceAge(1U - UINT32_MAX) == 2);
    for (unsigned hz : {3, 7, 14, 24, 44})
    {
        log.record(0, 0, periodUs(hz), 8, rc, 0, -128, 0);
        assert(log.at(log.count() - 1).hz == hz);
        const unsigned mixer = mixerPeriod(periodUs(hz), 5000);
        // Integer rounding loses less than one microsecond per mixer tick.
        assert(mixer >= 5000 && mixer < 6000 && periodUs(hz) % mixer < periodUs(hz) / mixer);
        const unsigned bytes = 11520 / (1000000 / mixer) * 87 / 100;
        assert(replyBudget(bytes, 27, 24) >= 15);
        for (unsigned rx = 4; rx <= 64; ++rx)
        {
            const auto tx = replyBudget(bytes, rx, 24);
            assert(!tx || (tx >= 10 && tx <= 24 && rx + tx <= bytes));
        }
    }
    assert(replyBudget(50, 50, 24) == 0);
    for (uint8_t denom : {4, 8, 16})
    {
        // For any single RC loss a wider gap is impossible even with the
        // service queue permanently full. Check telemetry and nonce wrap.
        unsigned last = 0, prev = 0, service = 0, longest = 0, loss = 0;
        for (unsigned slot = 1; slot <= 1024; ++slot)
        {
            if (slot % denom == 0) continue;
            if (serviceSlot(uint8_t(slot), denom))
            {
                assert(slot - service <= 8);
                service = slot;
                continue;
            }
            if (last) longest = std::max(longest, slot - last);
            if (prev) loss = std::max(loss, slot - prev);
            prev = last;
            last = slot;
        }
        assert(longest == 2 && loss == (denom == 4 ? 4U : 3U));
    }
    // Native millis() is fixed at zero. Seed old timestamps and verify that
    // even repeated values refresh exactly the switch present in this frame.
    for (auto mode : {smWideOr8ch, smHybridOr16ch})
    {
        OtaUpdateSerializers(mode, OTA4_PACKET_SIZE);
        OtaSetHybrid8NextSwitchIndex(0);
        uint32_t sticks[CRSF_NUM_CHANNELS] = {};
        for (OtaNonce = 0; OtaNonce < 16; ++OtaNonce)
        {
            OtaResetChannelDataComplete();
            assert(!otaChannelAges.seen);
            const unsigned index = mode == smWideOr8ch ? (OtaNonce + OtaNonce / 8) % 8 : OtaNonce % 7;
            if (index < 7)
                otaChannelAges.mark(77, index);
            OTA_Packet_s frame = {};
            OtaPackChannelData(&frame, sticks, false);
            OtaUnpackChannelData(&frame, ChannelData);
            assert(otaChannelAges.seen == (index == 7 ? 1U : 1U | (2U << index)));
            assert(!otaChannelAges.received[0]);
            if (index < 7)
                assert(!otaChannelAges.received[index + 1]);
        }
    }
    // Wide rotates by nonce, Hybrid rotates only on RC packets. A single
    // service packet in place of the next CH7 update has different effects.
    assert(ch7Gap(smWideOr8ch, 0) == 16 && ch7Gap(smWideOr8ch, 17) == 32);
    assert(ch7Gap(smHybridOr16ch, 0) == 9 && ch7Gap(smHybridOr16ch, 10) == 10);
    assert(periodUs(7) == 142857 && periodUs(14) == 71429 && periodUs(24) == 41667);
    assert(validRate(9) == 0 && !maySelect(5, false));
    for (unsigned i = 0; i < rateCount; ++i)
        assert(maySelect(i, false) && !maySelect(i, true));
    assert(Zarnitsa::bind.mod.interval == int32_t(periodUs(BINDING_RATE)));
    assert(bind50.mod.sf == SX1280_LORA_SF8 && bind50.mod.interval == 20000);
    assert(bind50.mod.PreambleLen == 12 && bind50.perf.TOA == 10798);
    const Profile profiles[] = {rate24, rate14, rate7, rate44, rate3};
    const uint32_t airtimes[] = {36960, 68781, 127336, 20410, 254672};
    const uint8_t rates[] = {24, 14, 7, 44, 3};
    const uint8_t sf[] = {10, 11, 12, 9, 12};
    const uint8_t preamble[] = {10, 8, 8, 12, 8};
    const uint8_t bw[] = {SX1280_LORA_BW_0800, SX1280_LORA_BW_0800, SX1280_LORA_BW_0800,
                          SX1280_LORA_BW_0800, SX1280_LORA_BW_0400};
    const uint8_t tlm[] = {TLM_RATIO_1_16, TLM_RATIO_1_16, TLM_RATIO_1_16, TLM_RATIO_1_16, TLM_RATIO_1_16};
    for (unsigned i = 0; i < rateCount; ++i)
    {
        const auto &mod = profiles[i].mod;
        const uint32_t interval = mod.interval, toa = profiles[i].perf.TOA;
        assert(mod.index == i && mod.enum_rate == RATE_ZARNITSA_24HZ + i);
        assert(mod.sf == sf[i] * 16 && mod.PreambleLen == preamble[i]);
        assert(mod.bw == bw[i] && mod.cr == SX1280_LORA_CR_LI_4_8);
        assert(mod.FHSShopInterval == 2 && mod.PayloadLength == 8 && mod.TLMinterval == tlm[i]);
        assert(interval == periodUs(rates[i]) && toa == airtimes[i]);
        // SX1280 Rev 3.3 §7.4.4.3, implicit 8-byte LI 4/8, no radio CRC.
        // Use quarter symbols to account for the 4.25-symbol overhead.
        const uint32_t bits = sf[i] <= 10 ? 144 : 128;
        const uint32_t perSymbol = sf[i] <= 10 ? sf[i] : sf[i] - 2;
        const uint32_t symbols = mod.PreambleLen + (bits + perSymbol - 1) / perSymbol;
        const uint64_t duration = (4 * symbols + 17) * (1ULL << sf[i]) * 1000000ULL;
        const uint64_t bwHz = bw[i] == SX1280_LORA_BW_0400 ? 1625000 : 3250000; // 4 × BW
        const uint32_t minimumUs = (duration + bwHz - 1) / bwHz;
        assert(toa >= minimumUs && toa - minimumUs < 100);
        assert(2 * minimumUs > interval); // halving BW wouldn't fit
        assert(quietWindow(100, interval, toa, false));
        assert(!quietWindow(0, interval, toa, true));
        assert(!quietWindow(interval / 2, interval, toa, false));
        // The response completes after the telemetry tick (CRC nonce has
        // advanced), but before the next uplink, even with CE listen time.
        const uint32_t cca[] = {1330, 2600, 5120, 700, 10240};
        assert(2 * toa + replyDelayUs > interval);
        assert(2 * toa + replyDelayUs + cca[i] + 500 < 2 * interval);
        const uint32_t dwell = scanDwellMs(interval);
        assert(dwell * 1000 > ((group + 1) * hopInterval + 1) * interval + toa);
        assert(!scanDue(dwell - 1, interval, true, false, false));
        assert(!scanDue(dwell, interval, false, false, false));
        assert(!scanDue(dwell, interval, true, true, false));
        assert(!scanDue(dwell, interval, true, false, true));
        // Cold start, lost announcement or cancelled switch: a disconnected
        // RX must visit the TX's SF even across millis() rollover.
        for (unsigned initial = 0; initial < rateCount; ++initial)
        {
            unsigned rxIndex = initial;
            uint32_t start = UINT32_MAX - 100;
            for (unsigned step = 0; step < rateCount &&
                            (profiles[rxIndex].mod.sf != mod.sf || profiles[rxIndex].mod.bw != mod.bw); ++step)
            {
                const uint32_t period = profiles[rxIndex].mod.interval;
                const uint32_t now = start + scanDwellMs(period);
                assert(scanDue(now - start, period, true, false, false));
                rxIndex = (rxIndex + 1) % rateCount;
                start = now;
            }
            assert(rxIndex == i);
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
            assert(seen[ch] == (ch == sync_channel ? expanded - channels + 1 : 1U));
    }
}

static void testNoise()
{
    reset(4);
    sample(0, true);
    rx::AutoTune_RxNoise(0);
    rx::AutoTune_RxNoise(-127);
    assert(!rx::noiseSamples[0]);
    for (int channel : {0, 5, 9, int(sync_channel)})
    {
        sample(channel, true);
        for (int i = 0; i < AUTOTUNE_MIN_SAMPLES; ++i)
            rx::AutoTune_RxNoise(-72);
    }
    assert(rx::computeAutoMask(nowMs) == rx::poolMask); // uniform background
    sample(13, true);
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
#if defined(Regulatory_Domain_EU_CE_2400)
    static_assert(Zarnitsa::channels == 80 && Zarnitsa::sequenceLength == 174, "CE grid changed");
#elif defined(ZARNITSA_ZN2500)
    static_assert(Zarnitsa::channels == 100 && Zarnitsa::sequenceLength == 218, "Incomplete extended grid");
#else
    static_assert(Zarnitsa::channels == 96 && Zarnitsa::sequenceLength == 210, "Incomplete ZN2700 grid");
    static_assert(Zarnitsa::firstHz == 2103125000UL && Zarnitsa::lastHz == 2696875000UL,
                  "Incorrect ZN2700 endpoints");
    static_assert(Zarnitsa::firstHz + 48 * Zarnitsa::stepHz == 2403125000UL, "Wrong SYNC");
#endif
    assert(sync_channel == domain.freq_count / 2);
    const unsigned lastBinStart = (domain.freq_count * 23 + 23) / 24;
    for (auto cfg : {&rx::autoTuneConfig, &tx::autoTuneConfig})
        *cfg = {17, {2100, 0}, {2700, 0}};
    rx::buildSubBandTable();
    tx::buildSubBandTable();
    assert(rx::poolMask == AUTOTUNE_MASK_FULL && rx::poolMask == tx::poolMask);
    rx::installMap(rx::poolMask);
    tx::installMap(tx::poolMask);
    // Check the real tuning words passed to the driver, including wrap
    // at the last hop. The SX1280 command carries only 24 frequency bits.
    const auto sync = FHSSgetInitialFreq();
    assert(sync < (1UL << 24));
    assert(uint32_t(sync * FREQ_STEP) == rx::channelHz(sync_channel));
    for (unsigned i = 0; i < primaryBandCount; ++i)
    {
        const auto reg = FHSSgetNextFreq();
        assert(reg < (1UL << 24));
        assert(uint32_t(reg * FREQ_STEP) == rx::channelHz(FHSSgetCurrChannel()));
    }
    assert(FHSSptr == 0);
    ChannelData[6] = CRSF_CHANNEL_VALUE_1000; // not controlled by CH7
    for (unsigned channel = 0; channel < domain.freq_count; ++channel)
    {
        const uint32_t expected = Zarnitsa::firstHz + channel * Zarnitsa::stepHz;
        assert(rx::channelHz(channel) == tx::channelHz(channel));
        assert(rx::channelHz(channel) <= expected && expected - rx::channelHz(channel) < 500);
        if (domain.freq_count == 96)
            assert(rx::chSubBand[channel] == channel / 4);
        assert(FHSSmapChannel(channel) == channel);
        FHSSsequence[0] = channel;
        for (unsigned slot = 0; slot < Zarnitsa::hopInterval; ++slot)
        {
            rx::AutoTune_RxSlot(true, false);
            rx::AutoTune_RxNoise(channel >= lastBinStart ? -64 : -102);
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
    assert(packet.applyNonce == 8); // 240 + 24, wrapping the nonce
    tx::AutoTune_MaybeApply(8);
    rx::AutoTune_MaybeApply(8);
    assert(rx::activeMask == reduced && tx::activeMask == reduced);
    for (unsigned channel = 0; channel < domain.freq_count; ++channel)
        assert(FHSSmapChannel(channel) < lastBinStart && FHSSmapChannel(channel) == tx::FHSSchannelRemap[channel]);
    assert(rx::computeAutoMask(AUTOTUNE_RECOVER_MS) == reduced);
    seedGrid();
    assert(probeCycle(23, true) == 1);
    assert(rx::computeAutoMask(2 * AUTOTUNE_RECOVER_MS) == reduced);
    for (int cycle = 0; cycle < 2; ++cycle)
        assert(probeCycle(23, true) == 1);
    assert(rx::computeAutoMask(3 * AUTOTUNE_RECOVER_MS) == AUTOTUNE_MASK_FULL);
}
#endif

static void testModeSwitches()
{
    reset();
    // Exercise the actual 8-byte OTA encoders: CH7 is multiplexed, while
    // the ARM command must arrive independently in every RC packet.
    uint32_t sticks[CRSF_NUM_CHANNELS] = {};
    for (auto mode : {smWideOr8ch, smHybridOr16ch})
    {
        OtaUpdateSerializers(mode, OTA4_PACKET_SIZE);
        for (auto position : {CRSF_CHANNEL_VALUE_1000, CRSF_CHANNEL_VALUE_MID, CRSF_CHANNEL_VALUE_2000})
        {
            sticks[6] = position;
            ChannelData[6] = CRSF_CHANNEL_VALUE_UNSET;
            for (OtaNonce = 0; OtaNonce < 16; ++OtaNonce)
            {
                sticks[4] = (OtaNonce & 1) ? CRSF_CHANNEL_VALUE_2000 : CRSF_CHANNEL_VALUE_1000;
                OTA_Packet_s frame = {};
                OtaPackChannelData(&frame, sticks, false);
                OtaGeneratePacketCrc(&frame);
                assert(OtaValidatePacketCrc(&frame));
                OtaUnpackChannelData(&frame, ChannelData);
                assert(isArmed == bool(OtaNonce & 1));
            }
            assert(ChannelData[6] != CRSF_CHANNEL_VALUE_UNSET);
            assert(rx::currentMode() == (position == CRSF_CHANNEL_VALUE_1000 ? rx::atModeOff :
                                         position == CRSF_CHANNEL_VALUE_MID ? rx::atModeAuto : rx::atModeForced));
        }
    }
    isArmed = false;

#if defined(ZARNITSA_SLOW_LINK)
    // The receiver waits for CH1..12 before delivering RC to the FC. Check
    // both switch encodings with actual gaps for SYNC and telemetry, starting
    // at every phase of the Wide switch rotation and crossing nonce wrap.
    for (uint8_t stored : {0, 1, 2, 3})
    for (uint8_t denom : {2, 4, 8, 16})
    for (unsigned start = 240; start < 256; ++start)
    {
        reset(denom);
        const auto mode = ZarnitsaSwitchMode(stored, false);
        assert(mode == (stored == 1 ? smHybridOr16ch : smWideOr8ch));
        assert(ZarnitsaSwitchMode(stored, true) == smHybridOr16ch);
        OTA_Packet_s sync = {};
        sync.std.type = PACKET_TYPE_SYNC;
        sync.std.sync.switchEncMode = mode;
        OtaUpdateSerializers(mode, OTA4_PACKET_SIZE);
        OtaGeneratePacketCrc(&sync);
        assert(OtaValidatePacketCrc(&sync));
        const auto rxMode = OtaSwitchMode_e(sync.std.sync.switchEncMode);
        OtaResetChannelDataComplete();
        for (auto &ch : ChannelData)
            ch = CRSF_CHANNEL_VALUE_UNSET;
        sticks[4] = CRSF_CHANNEL_VALUE_1000;
        sticks[6] = CRSF_CHANNEL_VALUE_2000;
        unsigned replies = 0;
        for (unsigned slot = 0; slot < 64; ++slot)
        {
            OtaNonce = start + slot;
            const bool telemetry = OtaNonce % denom == 0;
            rx::AutoTune_RxSlot(!telemetry, telemetry);
            if (telemetry)
            {
                ++replies;
                continue;
            }
            if (slot % 22 == 1)
                continue; // service slot
            OTA_Packet_s frame = {};
            OtaUpdateSerializers(mode, OTA4_PACKET_SIZE);
            OtaPackChannelData(&frame, sticks, false);
            OtaGeneratePacketCrc(&frame);
            OtaUpdateSerializers(rxMode, OTA4_PACKET_SIZE);
            assert(OtaValidatePacketCrc(&frame));
            OtaUnpackChannelData(&frame, ChannelData);
            assert(!isArmed);
            if (OtaIsChannelDataComplete(ChannelData))
                assert(rx::currentMode() == rx::atModeForced);
        }
        assert(replies == 64U / denom);
        assert(rx::sbSamples[rx::chSubBand[sync_channel]] == 64 - replies);
        assert(OtaIsChannelDataComplete(ChannelData) && rx::currentMode() == rx::atModeForced);
    }
#endif

    reset(16, false);
    ChannelData[6] = CRSF_CHANNEL_VALUE_2000;
    rx::AutoTune_RxUpdate(nowMs);
    assert(rx::candidate == rx::poolMask);
    ChannelData[6] = CRSF_CHANNEL_VALUE_1000; // before the next downlink
    OTA_AutoTune_s report = {};
    assert(!rx::AutoTune_RxGetTelemetry(&report));
    assert(rx::AutoTune_RxGetTelemetry(&report) && report.kind == AT_REPORT);
    rx::AutoTune_RxUpdate(nowMs + 1);
    assert(!rx::candidate);

    reset(16, false);
    assert(!FHSSremapActive && !FHSSprobeActive);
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
        assert(FHSSremapActive == (value == CRSF_CHANNEL_VALUE_2000));
        assert(!FHSSprobeActive);
        checkMaps();
        nowMs += AUTOTUNE_MIN_DWELL_MS;
    }
}

static void testBaseRange()
{
    reset(4, false);
    // Select centres 10..29 on both the 1 MHz and the 6.25 MHz grids.
    const bool wide = domain.freq_count == 96;
    const auto low = wide ? 2163 : 2410;
    const auto high = wide ? 2288 : 2430;
    rx::buildSubBandTable(low, high);
    tx::buildSubBandTable(low, high);
    rx::installMap(AUTOTUNE_BASE);
    tx::installMap(AUTOTUNE_BASE);
    checkMaps();
    for (unsigned ch = 0; ch < domain.freq_count; ++ch)
    {
        const auto f = FHSSmapChannel(ch);
        assert(f == sync_channel || (f >= 10 && f < 30));
    }
    rx::AutoTune_RxUpdate(nowMs);
    assert(rx::candidate == rx::preferredPlan && (rx::candidate & AUTOTUNE_BASE));
    OTA_AutoTune_s pkt = {};
    assert(!rx::AutoTune_RxGetTelemetry(&pkt));
    assert(rx::AutoTune_RxGetTelemetry(&pkt));
    tx::AutoTune_TxReceive(&pkt);
    assert(tx::AutoTune_TxGetConfirmation(&pkt));
    tx::AutoTune_TxConfirmationSent();
    rx::AutoTune_RxConfirm(&pkt);
    rx::AutoTune_MaybeApply(24);
    tx::AutoTune_MaybeApply(24);
    checkMaps();
    assert(FHSSprobeActive && FHSSmapChannel(60) != 60);
    seedGrid();
    for (int cycle = 0; cycle < 6; ++cycle)
        assert(probeCycle(rx::chSubBand[70], false) == 1);
    assert(rx::computeAutoMask(nowMs) == rx::preferredPlan);
    sample(12, false);
    sample(20, true);
    const auto wider = rx::computeAutoMask(nowMs);
    assert(wider == (rx::poolMask & ~(1UL << rx::chSubBand[12]) & ~(1UL << rx::chSubBand[70])));
    rx::installMap(wider);
    assert(FHSSmapChannel(60) == 60 && FHSSmapChannel(12) != 12);
    seedGrid();
    for (int cycle = 0; cycle < 6; ++cycle)
        assert(probeCycle(rx::chSubBand[12], true) == 1);
    assert(rx::computeAutoMask(AUTOTUNE_RECOVER_MS) == rx::preferredPlan);

    reset(4, false);
    rx::autoTuneConfig.channel = 0;
    rx::AutoTune_RxUpdate(nowMs);
    assert(!rx::candidate && !rx::AutoTune_RxGetTelemetry(&pkt));
    assert(!FHSSremapActive && !FHSSprobeActive);
}

#if defined(ZARNITSA_BASE_TLM)
struct TestRadio
{
    uint32_t currFreq;
    unsigned writes;
    bool listening;

    void SetFrequencyReg(uint32_t word, SX12XX_Radio_Number_t radios, bool listen)
    {
        assert(radios == SX12XX_Radio_All);
        currFreq = word;
        listening = listen;
        ++writes;
    }
};

static void checkReplyBand(unsigned low, unsigned high)
{
    rx::buildSubBandTable(low, high);
    tx::buildSubBandTable(low, high);
    assert(FHSStelemetryBaseActive && tx::FHSStelemetryBaseActive);
    assert(rx::inBase[sync_channel]); // always retained for control
    bool covered[Zarnitsa::channels] = {};
    for (unsigned ch = 0; ch < domain.freq_count; ++ch)
    {
        const uint8_t tlm = FHSStelemetryChannel[ch];
        assert(tlm < domain.freq_count && tlm == tx::FHSStelemetryChannel[ch]);
        covered[tlm] = true;
    }
    // Use the physical bounds, not inBase[]: that mask adds the SYNC
    // channel even when the user chose a range excluding the midpoint.
    for (unsigned ch = 0; ch < domain.freq_count; ++ch)
    {
        const auto hz = Zarnitsa::firstHz + ch * Zarnitsa::stepHz;
        assert(covered[ch] == (hz >= low * 1000000UL && hz <= high * 1000000UL));
    }

    rx::installMap(rx::poolMask & ~1U);
    assert(FHSSremapActive && FHSSprobeActive);
    for (unsigned denom : {1, 2, 4, 8, 16})
    {
        FHSSsetCurrIndex(0);
        // Cover the entire joint hop/telemetry cycle including nonce wrap.
        const unsigned slots = primaryBandCount * Zarnitsa::hopInterval;
        unsigned cycle = slots, retunes = 0;
        while (cycle % denom)
            cycle += slots;
        for (unsigned slot = 2; slot <= cycle; slot += 2)
        {
            const uint8_t previous = slot - 1;
            const bool reply = FHSSisTelemetrySlot(previous + 1, denom);
            assert(reply == (denom > 1 && slot % denom == 0));
            assert(!FHSSisTelemetrySlot(slot + 1, denom));
            const uint8_t before = FHSSgetCurrIndex();
            const uint32_t word = FHSSgetNextFreq(reply);
            const uint8_t hop = FHSSgetCurrIndex();
            const uint32_t control = FHSSgetCurrFreq();
            assert(uint32_t(control * FREQ_STEP) == rx::channelHz(FHSSgetCurrChannel()));
            if (FHSSonSyncChannel())
                assert(control == FHSSgetInitialFreq());

            // The flash handoff catches up the pointer without doing SPI.
            FHSSsetCurrIndex(before);
            FHSSsetCurrIndex(FHSSgetCurrIndex() + 1);
            assert(FHSSgetCurrFreq(reply) == word && FHSSgetCurrIndex() == hop);
            if (!reply)
            {
                assert(word == control);
                continue;
            }
            const auto hz = uint32_t(word * FREQ_STEP);
            assert(hz >= low * 1000000UL && hz <= high * 1000000UL);
            assert(hz == tx::channelHz(tx::FHSStelemetryChannel[FHSSsequence[hop]]));
            retunes += word != control;
            for (bool completed : {false, true})
            {
                // A blocked reply stays in continuous RX. No TX_DONE (or
                // deferred work) is available to restart it on this hop.
                TestRadio radio{word, 0, !completed};
                if (completed)
                {
                    assert(FHSSrestoreControl(radio, false) == (word != control));
                    assert(!radio.listening);
                    radio.listening = true; // RXnb in TXdoneISR
                }
                const bool fallback = FHSSrestoreControl(radio, true);
                assert(fallback == (!completed && word != control));
                assert(radio.listening);
                assert(radio.currFreq == control && radio.writes == unsigned(word != control));
                assert(FHSSgetCurrIndex() == hop);
                // The trace is recorded after the IRQ; it still names the reply channel.
                assert(rx::channelHz(FHSSgetCurrChannel(true)) == hz);
            }
        }
        assert(!FHSSgetCurrIndex() && bool(retunes) == (denom != 1));
    }
}

static void testTelemetryBaseBand()
{
    reset(4, false);
    const bool wide = domain.freq_count == 96;
    checkReplyBand(wide ? 2163 : 2410, wide ? 2288 : 2430); // outside SYNC
    checkReplyBand(wide ? 2300 : 2420, wide ? 2410 : 2470); // includes SYNC
    for (unsigned high : {0, 2401})
    {
        rx::buildSubBandTable(high ? 2400 : 0, high);
        tx::buildSubBandTable(high ? 2400 : 0, high);
        assert(!FHSStelemetryBaseActive && !tx::FHSStelemetryBaseActive);
        rx::installMap(rx::poolMask & ~1U);
        for (unsigned i = 0; i < primaryBandCount; ++i)
        {
            FHSSsetCurrIndex(i);
            assert(FHSSgetCurrFreq(true) == FHSSgetCurrFreq());
            TestRadio silent{FHSSgetCurrFreq(true), 0, true};
            assert(!FHSSrestoreControl(silent, true));
            assert(silent.listening && !silent.writes && FHSSgetCurrIndex() == i);
        }
    }
}
#endif

// Drop the first N proposals and confirmations. Start close to nonce wrap.
static void exchange(unsigned dropProposals, unsigned dropAcks, uint8_t denom)
{
    reset(denom);
    sample(0, false);
    sample(5, true);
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
        else if (tx::AutoTune_TxGetConfirmation(&pkt))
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
    // Keep ordinary telemetry interleaved. With 12 slots reserved for
    // confirmations there are 3, 2, 1 and 1 proposals respectively.
    const unsigned attempts = denom == 2 ? 3 : denom == 4 ? 2 : 1;
    const bool changed = dropProposals < attempts && dropAcks < 3;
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
#if defined(ZARNITSA_SLOW_LINK)
    OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
    OTA_Packet_s sync{};
    sync.std.type = PACKET_TYPE_SYNC;
    OtaGeneratePacketCrc(&sync);
    const bool compiledBase = FHSStelemetryBaseActive;
    useSaved = true;
    rx::AutoTune_Init();
    assert(rx::autoTuneConfig.channel == 0 && rx::autoTuneConfig.freqMax[0] == 2480);
    const auto savedTag = OtaCrcInitializer;
    auto mismatched = sync;
    assert(!OtaValidatePacketCrc(&mismatched));
    tx::AutoTune_Init();
    assert(OtaCrcInitializer == savedTag);
    // A Wi-Fi override is applied before the table is built. Channel 0
    // disables adaptation, not the configured reply band.
    assert(FHSStelemetryBaseActive && tx::FHSStelemetryBaseActive);
    for (unsigned ch = 0; ch < domain.freq_count; ++ch)
    {
        assert(FHSStelemetryChannel[ch] == tx::FHSStelemetryChannel[ch]);
        const auto hz = rx::channelHz(FHSStelemetryChannel[ch]);
        assert(hz >= 2400000000UL && hz < (domain.freq_count == 96 ? 2480000000UL : 2430000000UL));
    }
    if (domain.freq_count != 96)
    {
        assert(FHSSremapActive);
        for (unsigned i = 0; i < domain.freq_count; ++i)
            assert(FHSSmapChannel(i) == sync_channel || FHSSmapChannel(i) < 30);
    }
    useSaved = false;
    rx::AutoTune_Init();
    tx::AutoTune_Init();
    assert(FHSStelemetryBaseActive == compiledBase && tx::FHSStelemetryBaseActive == compiledBase);
    OtaUpdateCrcInitFromUid();
    assert(OtaValidatePacketCrc(&sync));
#endif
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

int main()
{
#if defined(ZARNITSA_SLOW_LINK)
    testPairRestore();
    testPairOrder();
    testModelRate();
    testWideService();
    testRateSelection();
    testMissedDisarm();
    testBenchChannels();
    testSlowLink();
    testNoise();
    testFullDomain();
#if !defined(CUSTOM_FREQ2)
    testTelemetryBaseBand();
#endif
#endif
    testQuality();
    testSessionReseed();
    testModeSwitches();
    testBaseRange();
    for (auto denom : {2, 4, 8, 16})
        for (unsigned down = 0; down <= 3; ++down)
            for (unsigned up = 0; up <= 3; ++up)
                exchange(down, up, denom);
    testReportAndReset();
    testCrc();
    puts("AUTO_TUNE: 64 loss scenarios, FHSS, link reset and both OTA sizes passed");
}
#endif
