#include "OTA.h"
#include "common.h"
#include "zarnitsa_input.h"
#include "zarnitsa_snapshot.h"
#include <cassert>
#include <thread>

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
}

static void testFrameHandoff()
{
    for (unsigned size = 0; size <= 255; ++size)
        assert(Zarnitsa::validRcSize(size) == (size == 24 || size == 25));
    Zarnitsa::RcInput mailbox;
    Zarnitsa::RcFrame frame;
    mailbox.readFromISR(frame);
    assert(!frame.received);
    uint32_t low[16], high[16];
    for (unsigned i = 0; i < 16; ++i) { low[i] = pos[0]; high[i] = pos[2]; }
    // CRSF status can disagree with raw CH5. A later input cannot change
    // any field after the timer samples a frame, even during packing.
    mailbox.publish(low, 16, true, 1);
    mailbox.readFromISR(frame);
    mailbox.publish(high, 16, false, 2);
    OtaUpdateSerializers(smHybridOr16ch, OTA4_PACKET_SIZE);
    OTA_Packet_s packet{};
    OtaPackChannelData(&packet, frame.channels, false);
    OtaUnpackChannelData(&packet, output);
    assert(frame.received == 1 && mailbox.timestamp() == 2);
    for (unsigned i = 0; i < 9; ++i)
        assert(output[i] == (i == 4 ? pos[2] : pos[0]));

    std::thread writer([&]() {
        for (unsigned i = 3; i <= 100000; ++i)
            mailbox.publish(i & 1 ? low : high, 16, i & 1, i);
    });
    do {
        mailbox.readFromISR(frame);
        for (unsigned i = 0; i < 12; ++i)
            assert(frame.channels[i] == (bool(frame.received & 1) != (i == 4) ? pos[0] : pos[2]));
        uint32_t stamp;
        const uint32_t local = mailbox.readChannel(15, stamp);
        assert(local == (stamp & 1 ? pos[0] : pos[2]));
    } while (frame.received < 100000);
    writer.join();
    mailbox.expire(99999); // stale check overlapped a fresh publication
    assert(mailbox.timestamp() == 100000);
    mailbox.expire(frame.received);
    mailbox.readFromISR(frame);
    assert(!Zarnitsa::handsetReady(frame.received, 100001)); // same micros() next wrap
    mailbox.publish(low, 16, false, UINT32_MAX - 50);
    assert(Zarnitsa::handsetReady(mailbox.timestamp(), 20));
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

static void testStickPrecision()
{
    // Every 11-bit input on each axis, including extended limits. Compare
    // actual packed bytes and decoded endpoints, not only representative sticks.
    for (unsigned n = 0; n < 2048; ++n)
    {
        for (unsigned i = 0; i < 4; ++i)
            input[i] = (n + 517 * i) % 2048;
        setState(n % 54);
        input[4] = pos[n & 2];
        OTA_Packet_s wide{}, snapshot{};
        OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
        OtaPackChannelData(&wide, input, n & 1);
        OtaUpdateSerializers(smHybridOr16ch, OTA4_PACKET_SIZE);
        OtaPackChannelData(&snapshot, input, n & 1);
        assert(!memcmp(&wide.std.rc.ch, &snapshot.std.rc.ch, sizeof(OTA_Channels_4x10)));
        assert(OtaUnpackChannelData(&snapshot, output) == bool(n & 1));
        for (unsigned i = 0; i < 4; ++i)
        {
            const unsigned limited = constrain(input[i], CRSF_CHANNEL_VALUE_STD_MIN, CRSF_CHANNEL_VALUE_STD_MAX);
            assert(output[i] == UINT10_to_CRSF(CRSF_to_UINT10(limited)));
        }
    }
}

static void testSync()
{
    using namespace Zarnitsa;
    OtaUpdateSerializers(smHybridOr16ch, OTA4_PACKET_SIZE);
    bool used[256] = {};
    for (unsigned i = 0; i < rateCount; ++i)
    {
        const uint8_t rate = RATE_ZARNITSA_24HZ + i;
        for (uint8_t power = 0; power < 16; ++power)
        {
            OTA_Packet_s packet{};
            packet.std.type = PACKET_TYPE_SYNC;
            auto &sync = packet.std.sync;
            sync.switchEncMode = smHybridOr16ch;
            sync.rfRateEnum = snapshotSync(rate, power);
            OtaGeneratePacketCrc(&packet);
            assert(OtaValidatePacketCrc(&packet));
            assert(!used[sync.rfRateEnum]);
            used[sync.rfRateEnum] = true;
            assert(snapshotRate(sync.rfRateEnum) == rate);
            assert(snapshotPower(sync.rfRateEnum) == power);
        }
    }
    for (unsigned tag = 0; tag < 256; ++tag)
        if (!used[tag])
            assert(snapshotRate(tag) == UINT8_MAX);
}

int main()
{
    testFrameHandoff();
    testStickPrecision();
    testSync();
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
            uint8_t code = transmit();
            if (code >= 54) code = transmit();
            assert(code == target);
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
