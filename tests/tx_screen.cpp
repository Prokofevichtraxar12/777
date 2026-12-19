// Exercise the module's real screen FSM and labels, without I2C or an RF board.
#include <cassert>
class String;
#include "../firmware/src/common.cpp"
// The native target has neither ESP implementation that consumes BIND_KEY.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "../firmware/lib/CONFIG/config.cpp"
#pragma GCC diagnostic pop

// Capture the commands leaving the screen instead of starting the CRSF router.
#define TX_MODULE_ENDPOINT_H
static struct {
    int rate = -1;
    void SetPacketRateIdx(uint8_t value, bool force) { assert(!force); rate = value; }
    void SetTlmRatio(uint8_t value) { config.SetTlm(value); }
    void SetSwitchMode(uint8_t) {}
    void SetAntennaMode(uint8_t) {}
    void SetPowerMax(uint8_t) {}
    void SetDynamicPower(uint8_t) {}
} crsfTransmitter;

#define OPT_HAS_GSENSOR false
#define OPT_HAS_THERMAL false
#define OPT_USE_TX_BACKPACK false
#include "../firmware/lib/SCREEN/menu.cpp"

TxConfig config;
firmware_options_t firmwareOptions{};
SX1280Driver::SX1280Driver() {}
PowerLevels_e PowerLevelContainer::CurrentPower = PWR_10mW;
Thermal thermal;
bool isArmed, RxWiFiReadyToSend, TxBackpackWiFiReadyToSend, VRxBackpackWiFiReadyToSend;
#if !defined(ZARNITSA_SLOW_LINK)
bool OtaIsFullRes;
#endif
void VtxTriggerSend() {}
void setWifiUpdateMode() {}
void scheduleRebootTime(unsigned long) {}
void EnterBindingModeSafely() {}
void devicesTriggerEvent(uint32_t) {}
void saveOptions() {}
bool OtaUidIsBound(const uint8_t *) { return false; }
struct Input : Handset {
    int minimum = 1;
    int getMinPacketInterval() const override { return minimum; }
    void Begin() override {}
    void End() override {}
    void handleInput() override {}
} input;
Handset *handset = &input;

static struct : Display {
    unsigned redraws = 0;
    uint8_t changed = 0, rate = 0xff, selected = 0xff;
    void displayIdleScreen(uint8_t flags, uint8_t index, uint8_t, uint8_t, uint8_t, uint8_t,
                           bool, uint8_t, uint8_t, message_index_t) override
    {
        ++redraws;
        changed = flags;
        rate = index;
    }
    void displayValue(menu_item_t, uint8_t index) override { selected = index; }
    void init() override {}
    void doScreenBackLight(screen_backlight_t) override {}
    void printScreenshot() override {}
    void displaySplashScreen() override {}
    void displayMainMenu(menu_item_t) override {}
    void displayBLEConfirm() override {}
    void displayBLEStatus() override {}
    void displayBindConfirm() override {}
    void displayBindStatus() override {}
    void displayWiFiConfirm() override {}
    void displayWiFiStatus() override {}
    void displayRunning() override {}
    void displaySending() override {}
    void displayLinkstats() override {}
} screen;
Display *display = &screen;
FiniteStateMachine state_machine(entry_fsm);

static void press(fsm_event_t event)
{
    static uint32_t now;
    state_machine.handleEvent(now += 100, event);
}

int main()
{
    config.SetRate(4);
    state_machine.start(0, STATE_IDLE);
    assert(screen.rate == 4); // No active waveform during initialization.
    ExpressLRS_currAirRate_Modparams = get_elrs_airRateConfig(4);
    assert(config.SetModelId(1));
    assert(config.GetRate() == 0);
    press(EVENT_TIMEOUT);
    press(EVENT_LONG_ENTER);
    press(EVENT_ENTER);
    assert(state_machine.getParentState() == STATE_PACKET);
    printf("Module screen (%s): saved=%s, applied=%s, idle=%s, initial selection=%s\n",
           screen.getValue(STATE_SWITCH, 1), screen.getValue(STATE_PACKET, config.GetRate()),
           screen.getValue(STATE_PACKET, ExpressLRS_currAirRate_Modparams->index),
           screen.getValue(STATE_PACKET, screen.rate), screen.getValue(STATE_PACKET, screen.selected));
#if defined(ZARNITSA_SLOW_LINK)
    assert(screen.rate == 4 && screen.selected == 4 && screen.redraws == 1);
    assert(!strcmp(display->getValue(STATE_PACKET, screen.rate), "3Hz"));
    input.minimum = 333334; // No suitable rate; either key must return without changing the selection.
    press(EVENT_DOWN);
    assert(screen.selected == 4);
    press(EVENT_UP);
    assert(screen.selected == 4);
    input.minimum = 140000; // Only 7 Hz and 3 Hz fit.
    press(EVENT_DOWN);
    assert(screen.selected == 2);
    press(EVENT_UP);
    assert(screen.selected == 4);
    input.minimum = 1;
    press(EVENT_ENTER);
    assert(crsfTransmitter.rate == 4 && config.GetRate() == 0);
    press(EVENT_LEFT);
    for (unsigned i = 0; i < Zarnitsa::rateCount; ++i)
    {
        ExpressLRS_currAirRate_Modparams = get_elrs_airRateConfig(i);
        press(EVENT_TIMEOUT);
        assert(screen.rate == i && (screen.changed & CHANGED_RATE));
        const unsigned frames = screen.redraws;
        press(EVENT_TIMEOUT);
        assert(screen.redraws == frames);
    }
    config.SetRate(2);
    InBindingMode = true;
    ExpressLRS_currAirRate_Modparams = &ZarnitsaBindMod;
    press(EVENT_TIMEOUT);
    assert(screen.rate == 2); // Never interpret the dedicated Bind index as a working rate.
    InBindingMode = false;
    press(EVENT_TIMEOUT);
    assert(screen.rate == 2); // Until the radio finishes reconfiguration.
    ExpressLRS_currAirRate_Modparams = get_elrs_airRateConfig(3);
    press(EVENT_TIMEOUT);
    assert(screen.rate == 3);
#else
    assert(screen.rate == 0 && screen.selected == 0); // Stock menu keeps its stored preference.
    press(EVENT_LEFT);
    press(EVENT_LEFT);
#endif

    press(EVENT_LONG_ENTER);
    press(EVENT_DOWN);
    press(EVENT_ENTER);
    assert(state_machine.getParentState() == STATE_TELEMETRY);
    assert(screen.selected == TLM_RATIO_STD);
#if defined(ZARNITSA_SLOW_LINK)
    for (auto ratio : {TLM_RATIO_1_16, TLM_RATIO_1_8, TLM_RATIO_1_4, TLM_RATIO_1_2, TLM_RATIO_STD})
    {
        press(EVENT_DOWN);
        assert(screen.selected == ratio);
    }
    press(EVENT_UP);
    assert(screen.selected == TLM_RATIO_1_2);
    press(EVENT_ENTER);
    assert(config.GetTlm() == TLM_RATIO_1_2);
    press(EVENT_ENTER);
    assert(screen.selected == TLM_RATIO_1_2);
    for (auto ratio : {TLM_RATIO_1_4, TLM_RATIO_1_8, TLM_RATIO_1_16, TLM_RATIO_STD})
    {
        press(EVENT_UP);
        assert(screen.selected == ratio);
    }
#else
    press(EVENT_DOWN);
    assert(screen.selected == TLM_RATIO_NO_TLM);
#endif
    puts("Module screen: rate readback, model selection and telemetry navigation OK");
}
