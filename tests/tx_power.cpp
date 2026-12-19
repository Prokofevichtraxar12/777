// Exercise the actual handset input and switch logic with a controllable clock.
#include <cassert>
class String;
#include "targets.h"
static uint32_t nowUs;
#define micros() nowUs
#include "../firmware/lib/TXPOWER/txpower.cpp"

struct Input : Handset
{
    void Begin() override {}
    void End() override {}
    void handleInput() override {}
} input;

Handset *handset = &input;
bool InBindingMode = false;
connectionState_e connectionState = disconnected;
firmware_options_t firmwareOptions = {};
uint32_t ChannelData[CRSF_NUM_CHANNELS];
PowerLevels_e PowerLevelContainer::CurrentPower = PWR_10mW;
static int writes = 0;

#if defined(Regulatory_Domain_EU_CE_2400)
bool LbtIsEnabled = false;
void LbtEnableIfRequired() { LbtIsEnabled = TxPower_Level(PWR_10mW) > PWR_10mW; }
#endif

void POWERMGNT::setPower(PowerLevels_e level)
{
#if defined(Regulatory_Domain_EU_CE_2400)
    assert(LbtIsEnabled || level <= PWR_10mW);
#endif
    assert(level >= getMinPower() && level <= getMaxPower());
    CurrentPower = level;
    ++writes;
}

static void sample(uint32_t value)
{
    uint32_t channels[CRSF_NUM_CHANNELS] = {};
    const unsigned index = txPowerConfig.channel - 1;
    channels[index] = value;
    input.RCDataReceived(channels, CRSF_NUM_CHANNELS, false);
    Zarnitsa::RcFrame frame;
    input.readFromISR(frame);
    uint32_t stamp;
    assert(input.readChannel(index, stamp) == value && stamp == nowUs);
    assert(frame.received == nowUs);
    if (index < 12)
        assert(frame.channels[index] == value);
    assert(frame.channels[4] == CRSF_CHANNEL_VALUE_1000);
}

int main()
{
    TxPower_Init();
    assert(TxPower_Level(PWR_100mW) == PWR_100mW && TxPower_Dynamic(true));
#ifdef INVALID_SWITCH
    assert(txPowerConfig.channel == 0);
    return 0;
#endif
    assert((txPowerConfig.channel == 12 || txPowerConfig.channel == 16) && txPowerConfig.posCount == 3);
    TxPower_Update(250); // no handset data yet
    nowUs = 100;
    sample(CRSF_CHANNEL_VALUE_UNSET);
    TxPower_Update(500);
    sample(CRSF_CHANNEL_VALUE_STD_MIN);
    nowUs += 1000001;
    TxPower_Update(750); // stale
    assert(writes == 0);
    sample(CRSF_CHANNEL_VALUE_STD_MIN);
    // The next CRSF frame has started updating the shared array, but
    // it has not yet published a timestamp. Use only the committed frame.
    ChannelData[txPowerConfig.channel - 1] = CRSF_CHANNEL_VALUE_STD_MAX;
    TxPower_Update(1000);
    assert(writes == 1 && POWERMGNT::currPower() == PWR_25mW);
    assert(TxPower_Level(PWR_100mW) == PWR_25mW && !TxPower_Dynamic(true));
    connectionState = connected;
    sample(CRSF_CHANNEL_VALUE_MID);
    TxPower_Update(1249);
    assert(writes == 1);
    TxPower_Update(1250);
    assert(writes == 2 && POWERMGNT::currPower() == PWR_50mW); // -90 cannot round up to 100
    assert(TxPower_Level(PWR_100mW) == PWR_50mW && TxPower_Dynamic(false));
    TxPower_Update(1500);
    assert(writes == 2);
    sample(CRSF_CHANNEL_VALUE_STD_MAX);
    InBindingMode = true;
    TxPower_Update(1750);
    assert(writes == 2);
    InBindingMode = false;
    TxPower_Update(2000);
    assert(writes == 3 && POWERMGNT::currPower() == POWERMGNT::getMaxPower());
    assert(TxPower_Level(PWR_10mW) == POWERMGNT::getMaxPower() && !TxPower_Dynamic(true));
    sample(CRSF_CHANNEL_VALUE_STD_MIN);
    uint32_t shortInput[8] = {};
    ++nowUs;
    input.RCDataReceived(shortInput, 8, false);
    TxPower_Update(2250);
    assert(writes == 3); // CH12/16 absent, do not apply a stale position
    ++nowUs;
    input.RCDataReceived(shortInput, 4, true);
    assert(input.GetRCdataLastRecv() == nowUs - 1); // no CH5, no fresh input
}
