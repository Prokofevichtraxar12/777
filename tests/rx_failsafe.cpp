// Legacy build flags must not make a stale ARM/throttle sample look fresh.
#include <cassert>
#include "common.h"
#include "crsf_protocol.h"
#include "failsafe.h"

connectionState_e connectionState = connected;
uint32_t LastValidPacket = 1000;
uint32_t ChannelData[CRSF_NUM_CHANNELS];
void crsfRCFrameAvailable() { assert(false && "synthetic RC frame"); }

int main()
{
    Failsafe_Init();
    ChannelData[2] = CRSF_CHANNEL_VALUE_2000;
    ChannelData[4] = CRSF_CHANNEL_VALUE_2000;
    ChannelData[11] = CRSF_CHANNEL_VALUE_MID;
    Failsafe_Update(1000);
    // A disarm must never be overwritten by the earlier snapshot.
    ChannelData[2] = CRSF_CHANNEL_VALUE_1000;
    ChannelData[4] = CRSF_CHANNEL_VALUE_1000;
    for (uint32_t now : {1300U, 7000U, 12000U})
    {
        Failsafe_Update(now);
        assert(ChannelData[2] == CRSF_CHANNEL_VALUE_1000);
        assert(ChannelData[4] == CRSF_CHANNEL_VALUE_1000);
        connectionState = disconnected;
    }
    connectionState = connected;
    LastValidPacket = 13000;
    ChannelData[11] = CRSF_CHANNEL_VALUE_2000;
    Failsafe_Update(13000);
    assert(ChannelData[2] == CRSF_CHANNEL_VALUE_1000);
    assert(ChannelData[4] == CRSF_CHANNEL_VALUE_1000);
}
