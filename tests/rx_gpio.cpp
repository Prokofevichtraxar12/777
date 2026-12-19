// Real device callbacks, with GPIO operations recorded in place of hardware.
#include <cassert>
#include "devButton.h"
#include "devLED.h"
#include "relay.h"
#include "crsf_protocol.h"
#include "OTA.h"

connectionState_e connectionState = disconnected;
bool connectionHasModelMatch = true, teamraceHasModelMatch = true, InBindingMode = false;
uint32_t ChannelData[CRSF_NUM_CHANNELS];
OtaChannelAges otaChannelAges;
expresslrs_rf_pref_params_s perf = {};
expresslrs_rf_pref_params_s *ExpressLRS_currAirRate_RFperfParams = &perf;

static int modes[6], levels[6], writes[6], reads[6];
void pinMode(int pin, int mode)
{
    assert(pin > 0 && pin < 6);
    modes[pin] = mode;
}
void digitalWrite(int pin, int level)
{
    assert(pin > 0 && pin < 6 && modes[pin] == OUTPUT);
    levels[pin] = level;
    ++writes[pin];
}
int digitalRead(int pin)
{
    assert(pin > 0 && pin < 6 && modes[pin] == INPUT_PULLUP);
    ++reads[pin];
    return HIGH;
}

int main()
{
    constexpr int red = GPIO_PIN_LED_RED, button = GPIO_PIN_BUTTON;
    // Match setup order: UI devices initialize before Relay_Init, start later.
    assert(LED_device.initialize() && Button_device.initialize());
    assert(!Relay_OwnsPin(UNDEF_PIN));
    assert(writes[red] == (EXPECT_LED ? 0 : 2));
    Relay_Init();
    LED_device.start();
    Button_device.start();
    Button_device.timeout();
    assert(reads[button] == !EXPECT_BUTTON && reads[GPIO_PIN_BUTTON2] == 1);
    assert(modes[button] == (EXPECT_BUTTON ? OUTPUT : INPUT_PULLUP));
    for (auto state : {connected, disconnected, wifiUpdate, serialUpdate, radioFailed, noCrossfire})
    {
        connectionState = state;
        for (bool binding : {false, true})
        {
            InBindingMode = binding;
            if (LED_device.event() > 0)
                LED_device.timeout();
        }
    }
    assert(EXPECT_LED ? writes[red] == 1 : writes[red] > 2);
    assert(writes[GPIO_PIN_LED_GREEN] > 1);
    InBindingMode = false;
    connectionState = connected;
    perf.DisconnectTimeoutMs = 1000;
    otaChannelAges.mark(0, 2); // CH8
    otaChannelAges.mark(0, 3); // CH9
    if (EXPECT_LED)
    {
        // CH8, position 1 of 3. The normal 988us endpoint is below 1000us.
        ChannelData[7] = CRSF_CHANNEL_VALUE_STD_MIN;
        Relay_Update(20);
        assert(levels[red] == HIGH);
        connectionHasModelMatch = false;
        Relay_Update(40);
        assert(levels[red] == LOW);
        connectionHasModelMatch = true;
        ChannelData[7] = CRSF_CHANNEL_VALUE_STD_MAX;
        Relay_Update(60);
        assert(levels[red] == LOW);
    }
    if (EXPECT_BUTTON)
    {
        // CH9, position 3, inverted. Missing data is not position 3.
        ChannelData[8] = CRSF_CHANNEL_VALUE_UNSET;
        Relay_Update(80);
        assert(levels[button] == HIGH);
        ChannelData[8] = CRSF_CHANNEL_VALUE_STD_MAX;
        Relay_Update(100);
        assert(levels[button] == LOW);
        connectionState = disconnected;
        Relay_Update(120);
        assert(levels[button] == HIGH);
    }
    if (EXPECT_LED)
    {
        connectionState = connected;
        ChannelData[7] = CRSF_CHANNEL_VALUE_STD_MIN;
        Relay_Update(140);
        assert(levels[red] == HIGH);
        Relay_Update(1100); // still connected but no new RC
        assert(levels[red] == LOW);
        otaChannelAges.seen = 0;
        otaChannelAges.mark(1120, 3); // resync, CH8 not received yet
        Relay_Update(1120);
        assert(levels[red] == LOW);
    }
}
