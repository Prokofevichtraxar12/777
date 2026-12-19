// Native TX -> lossy link -> unmodified RX. No radio, clock or handset needed.
#include "OTA.h"
#include "common.h"
#include <cassert>

Stream *BackpackOrLogStrm = &Serial;
connectionState_e connectionState = connected;
uint8_t ExpressLRS_currTlmDenom = 4;
static uint32_t input[CRSF_NUM_CHANNELS], output[CRSF_NUM_CHANNELS];
constexpr unsigned lo = CRSF_CHANNEL_VALUE_1000, hi = CRSF_CHANNEL_VALUE_2000;
#if defined(ZARNITSA_SLOW_LINK) && defined(ZN_FAST_MASK)
constexpr unsigned mask = ZN_FAST_MASK;
#else
constexpr unsigned mask = 0;
#endif

static bool selected(unsigned i) { return mask & (1U << i); }

static void reset(unsigned start)
{
    OtaUpdateSerializers(smHybridOr16ch, OTA4_PACKET_SIZE);
    OtaSetHybrid8NextSwitchIndex(start);
    OtaResetChannelDataComplete();
    for (auto &ch : input) ch = lo;
    for (auto &ch : output) ch = CRSF_CHANNEL_VALUE_UNSET;
    OtaNonce = 240;
}

// Advance the real codec only on RC opportunities. Include skipped RF slots
// and wrap the nonce. Verify the index, position, sticks, ARM and ACK on wire.
static unsigned packet(bool drop = false)
{
    do { ++OtaNonce; } while ((ExpressLRS_currTlmDenom > 1 && OtaNonce % ExpressLRS_currTlmDenom == 0)
                              || OtaNonce % 22 == 1);
    const bool ack = OtaNonce & 4, armed = OtaNonce & 2;
    input[4] = armed ? hi : lo;
    for (unsigned i = 0; i < 4; ++i)
        input[i] = lo + (OtaNonce * 19 + i * 401) % (hi - lo);
    OTA_Packet_s frame = {};
    OtaPackChannelData(&frame, input, ack);
    OtaGeneratePacketCrc(&frame);
    assert(frame.std.type == PACKET_TYPE_RCDATA && frame.std.rc.isArmed == armed);
    const unsigned wire = frame.std.rc.switches;
    const unsigned index = std::min(6U, (wire >> 3) & 7U);
    const unsigned raw = input[5 + index];
    const unsigned position = index == 6 ? CRSF_to_N(raw, 16) : CRSF_to_SWITCH3b(raw);
    assert(wire == ((unsigned(ack) << 6) | (index << 3) | position));
    if (!drop)
    {
        uint32_t before[7];
        memcpy(before, output + 5, sizeof(before));
        assert(OtaValidatePacketCrc(&frame));
        assert(OtaUnpackChannelData(&frame, output) == ack);
        assert(isArmed == armed && output[4] == input[4]);
        for (unsigned i = 0; i < 4; ++i)
            assert(output[i] == UINT10_to_CRSF(CRSF_to_UINT10(input[i])));
        const unsigned decoded = index == 6 ? N_to_CRSF(position, 15) : SWITCH3b_to_CRSF(position);
        for (unsigned i = 0; i < 7; ++i)
            assert(output[i + 5] == (i == index ? decoded : before[i]));
    }
    return index;
}

static void coldStart()
{
    for (unsigned phase = 0; phase < 7; ++phase)
    for (unsigned offline : {0U, 21U})
    {
        reset(phase);
        for (unsigned n = 0; n < offline + 7; ++n)
        {
            connectionState = n < offline ? disconnected : connected;
            for (unsigned i = 5; i < 12; ++i)
                input[i] = n % 2 ? hi : lo;
            assert(packet(n < offline) == (phase + n) % 7);
            assert(OtaIsChannelDataComplete(output) == (n == offline + 6));
        }
    }
}

static void idle(unsigned start)
{
    reset(start);
    for (unsigned n = 0; n < 14; ++n)
    {
        // Jitter within the same wire position must not consume priority.
        for (unsigned i = 5; i < 12; ++i)
            input[i] = lo + n;
        assert(packet() == (start + n) % 7);
    }
    assert(OtaIsChannelDataComplete(output));
}

static void changesAndDrops()
{
    for (unsigned i = 0; i < 7; ++i)
    for (unsigned pos = 0; pos < (i == 6 ? 16U : 8U); ++pos)
    {
        if (i != 6 && pos == 6) continue; // 0..5 plus center (7)
        const unsigned start = (i + 1) % 7;
        idle(start); // i has just been sent
        input[i + 5] = i == 6 ? N_to_CRSF(pos, 15) : SWITCH3b_to_CRSF(pos);
        const bool priority = selected(i) && pos != 0;
        assert(packet(true) == (priority ? i : start)); // lose this packet
        assert(output[i + 5] == lo);
        // No stale retransmit queue. The normal sweep repairs a missed change.
        for (unsigned n = 0; n < 7; ++n)
            assert(packet() == (start + !priority + n) % 7);
        assert(output[i + 5] == input[i + 5]);
    }
}

static void sustainedChanges()
{
    unsigned start = 0;
    while (selected(start)) ++start;
    idle(start);
    // Change all channels simultaneously, then keep changing each packed
    // switch. All selected switches should win once before any repeats.
    for (unsigned i = 5; i < 12; ++i) input[i] = hi;
    unsigned last[7] = {}, received[7] = {}, seenFast = 0, longest = 0;
    bool extras[11] = {};
    unsigned ordinary = start;
    for (unsigned n = 1; n <= 2048; ++n)
    {
        const bool drop = n % 29 == 1;
        const unsigned index = packet(drop);
        if (seenFast != mask)
        {
            assert(selected(index) && !(seenFast & (1U << index)));
            seenFast |= 1U << index;
        }
        extras[n % 11] = index != ordinary;
        if (index == ordinary)
            ordinary = (ordinary + 1) % 7;
        else
            assert(selected(index));
        unsigned count = 0;
        for (bool extra : extras) count += extra;
        assert(count <= 4);
        longest = std::max(longest, n - last[index]);
        last[index] = n;
        if (!drop) received[index] = n;
        for (unsigned i = 0; i < 7; ++i)
        {
            assert(n - last[i] < 11);
            assert(n - received[i] < 22); // isolated drops
        }
        input[index + 5] = input[index + 5] == hi ? lo : hi;
    }
    assert(longest == (mask ? 11U : 7U));
}

static void wideUnchanged()
{
    OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
    for (unsigned n = 0; n < 256; ++n)
    {
        OtaNonce = n;
        linkStats.uplink_TX_Power = 3;
        for (unsigned i = 0; i < 7; ++i)
            input[i + 5] = N_to_CRSF((n + i) % 64, 63);
        OTA_Packet_s frame = {};
        OtaPackChannelData(&frame, input, false);
        const unsigned index = (n + (n / 8) % 2) % 8;
        assert(frame.std.rc.switches == (index == 7 ? 3 : CRSF_to_N(input[index + 5], 64)));
    }
}

int main()
{
    coldStart();
    for (uint8_t denom : {1, 2, 4, 8, 16})
    {
        ExpressLRS_currTlmDenom = denom;
        connectionState = denom == 1 ? disconnected : connected;
        changesAndDrops();
        sustainedChanges();
    }
    wideUnchanged();
    printf("Hybrid mask %u: cold start, positions, motion and loss passed\n", mask);
}
