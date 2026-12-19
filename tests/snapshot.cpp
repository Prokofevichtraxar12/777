#include "OTA.h"
#include "common.h"
#include "zarnitsa_snapshot.h"
#include <cassert>

Stream *BackpackOrLogStrm = &Serial;
uint8_t ExpressLRS_currTlmDenom = 4;
static uint32_t input[16], output[16];
static constexpr unsigned pos[] = {191, 992, 1792};

static void setState(unsigned state)
{
    input[5] = pos[state / 18];
    input[6] = pos[state / 6 % 3];
    input[7] = pos[state / 2 % 3];
    input[8] = pos[2 * (state % 2)];
    for (unsigned i = 9; i < 12; ++i)
        input[i] = pos[(state + i) % 3];
    OtaPublishSnapshot(input);
}

static uint8_t transmit(bool drop = false)
{
    ++OtaNonce;
    const bool ack = OtaNonce & 1;
    input[4] = pos[OtaNonce & 2];
    OTA_Packet_s pkt{};
    OtaPackChannelData(&pkt, input, ack);
    const uint8_t code = pkt.std.rc.switches & 63;
    assert(code < 63);
    OtaGeneratePacketCrc(&pkt);
    if (!drop)
    {
        assert(OtaValidatePacketCrc(&pkt));
        assert(OtaUnpackChannelData(&pkt, output) == ack);
        for (int i = 0; i < 4; ++i)
            assert(output[i] == UINT10_to_CRSF(CRSF_to_UINT10(input[i])));
        assert(output[4] == input[4] && output[13] == input[4]);
        if (code >= 54)
        {
            const unsigned ch = 9 + (code - 54) / 3;
            assert(output[ch] == input[ch]);
        }
    }
    return code;
}

int main()
{
    static_assert(Zarnitsa::wireRevision == 5, "Snapshot requires a distinct paired revision");
    for (int rate = 40; rate <= 43; ++rate)
        for (int power = 0; power < 16; ++power)
        {
            auto tag = Zarnitsa::snapshotSync(rate, power);
            assert(Zarnitsa::snapshotRate(tag) == rate && Zarnitsa::snapshotPower(tag) == power);
        }
    for (unsigned i = 0; i < 4; ++i)
        input[i] = 200 + i * 351;
    for (unsigned state = 0; state < 54; ++state)
    {
        OtaUpdateSerializers(smHybridOr16ch, OTA4_PACKET_SIZE);
        OtaResetChannelDataComplete();
        for (auto &v : output) v = CRSF_CHANNEL_VALUE_UNSET;
        setState(state);
        for (unsigned i = 0; i < 6; ++i)
        {
            uint8_t code = transmit();
            assert(i % 2 ? code >= 54 : code == state);
            assert(OtaIsChannelDataComplete(output) == (i == 5));
        }
        assert(otaChannelAges.seen == 255);
        for (int i = 5; i <= 11; ++i) assert(output[i] == input[i]);
        for (unsigned target = 0; target < 54; ++target)
        {
            setState(state);
            while (transmit() >= 54) {}
            setState(target);
            transmit(true); // lose the first opportunity, no feedback to TX
            for (int i = 0; i < 4; ++i) input[5 + i] = 0; // shared input changes mid-read
            uint8_t code = transmit();
            if (code >= 54) code = transmit();
            assert(code == target);
            setState(target);
            for (int i = 5; i <= 8; ++i) assert(output[i] == input[i]);
        }
    }
    unsigned last[4] = {};
    for (unsigned n = 1; n <= 4096; ++n)
    {
        setState(n % 54);
        const auto code = transmit();
        last[code < 54 ? 0 : 1 + (code - 54) / 3] = n;
        for (int i = 0; i < 4; ++i) assert(n - last[i] < (i ? 12 : 2));
    }
    OTA_Packet_s invalid{};
    invalid.std.rc.switches = 127;
    uint32_t before[16];
    memcpy(before, output, sizeof(output));
    assert(!OtaUnpackChannelData(&invalid, output));
    assert(!memcmp(before, output, sizeof(output)));
    OTA_Packet_s mismatch{};
    OtaPackChannelData(&mismatch, input, true);
    OtaGeneratePacketCrc(&mismatch);
    OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
    assert(!OtaValidatePacketCrc(&mismatch));
    puts("Snapshot: all states, transitions, loss, fairness, mode mismatch and SYNC passed");
}
