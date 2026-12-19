// Use the real rate table and LBT path with a deterministic clock and RSSI.
#include <cassert>
#include "targets.h"
#include "POWERMGNT.h"

#define RATE_MAX Zarnitsa::rateCount
#include "../firmware/src/common.cpp"
#include "../firmware/lib/FHSS/FHSS.cpp"

firmware_options_t firmwareOptions{};
const char version[] = "test";
static uint32_t nowUs;
static int8_t sample;
SX1280Driver::SX1280Driver() : currOpmode(SX1280_MODE_STDBY_RC) {}
void SX1280Driver::SetMode(SX1280_RadioOperatingModes_t mode, SX12XX_Radio_Number_t)
{
    currOpmode = mode;
}

void SX1280Driver::RXnb()
{
    currOpmode = SX1280_MODE_RX_CONT;
}

void SX1280Driver::SetFrequencyReg(uint32_t word, SX12XX_Radio_Number_t radio, bool listen)
{
    assert(radio == SX12XX_Radio_All && listen);
    currFreq = word;
    RXnb();
}

int8_t SX1280Driver::GetRssiInst(SX12XX_Radio_Number_t radio)
{
    assert(radio == SX12XX_Radio_1 && IsReceiving());
    return sample;
}

using POWERMGNT = PowerLevelContainer;
PowerLevels_e PowerLevelContainer::CurrentPower = PWR_100mW;
static struct {
    PowerLevels_e GetPower() const { return POWERMGNT::currPower(); }
} config;

#define micros() nowUs
#define delayMicroseconds(us) (nowUs += (us))
#include "../firmware/lib/LBT/LBT.cpp"

int main()
{
    assert(ZarnitsaBindMod.radio_type == RadioBandMod::LORA_2G4);
    FHSSrandomiseFHSSsequence(123);
    FHSStelemetryBaseActive = true;
    FHSStelemetryChannel[sync_channel] = 12;
    assert(FHSSgetCurrFreq(true) != FHSSgetCurrFreq());
    for (uint8_t i = 0; i < RATE_MAX; ++i)
    {
        auto *mode = get_elrs_airRateConfig(i);
        assert(mode->radio_type == RadioBandMod::LORA_2G4);
        uint8_t decoded;
        assert(enumRatetoIndex(mode->enum_rate, decoded) && decoded == i);
        assert(get_elrs_HandsetRate_max(i, 5000) == i);
        assert(get_elrs_HandsetRate_max(i, 150000) == Zarnitsa::rate3.mod.index);
        assert(get_elrs_HandsetRate_max(i, 333334) == RATE_MAX);

        ExpressLRS_currAirRate_Modparams = mode;
        LbtEnableIfRequired();
        assert(LbtIsEnabled);
        const uint32_t delays[] = {1330, 2600, 5120, 700, 10240};
        const int8_t cutoff = mode->enum_rate == RATE_ZARNITSA_3HZ ? -74 : -71;
        // Time listening to a reply must not count towards CCA on the
        // control channel. A second restore must not restart that window.
        Radio.SetFrequencyReg(FHSSgetCurrFreq(true), SX12XX_Radio_All, true);
        nowUs = UINT32_MAX - 20000;
        LbtCcaTimerStart();
        nowUs = UINT32_MAX - 100;
        assert(FHSSrestoreControl(Radio, LbtIsEnabled));
        LbtCcaTimerStart();
        const uint32_t start = nowUs;
        nowUs += 200;
        assert(!FHSSrestoreControl(Radio, LbtIsEnabled));
        assert(Radio.currFreq == FHSSgetCurrFreq() && FHSSgetCurrIndex() == 0);
        sample = cutoff;
        assert(LbtChannelIsClear(SX12XX_Radio_1) == SX12XX_Radio_NONE);
        assert(nowUs - start == delays[i]);
        sample = cutoff - 1;
        assert(LbtChannelIsClear(SX12XX_Radio_All) == SX12XX_Radio_1);
        assert(LbtChannelIsClear(SX12XX_Radio_NONE) == SX12XX_Radio_NONE);
        assert(nowUs - start == delays[i]);
        // A new configuration or power-switch transition can leave the
        // chip idle with an old CCA timestamp. A busy channel must block.
        Radio.SetTxIdleMode();
        sample = cutoff;
        nowUs += 20000;
        const uint32_t idle = nowUs;
        assert(LbtChannelIsClear(SX12XX_Radio_All) == SX12XX_Radio_NONE);
        assert(nowUs - idle == delays[i]);
    }
    puts("Five RF modes: handset limits, CE listen time and bandwidth-dependent thresholds passed");
}
