// Exercise the actual immediate and deferred RX dispatchers, with only the
// hardware serial port, clock and persistent configuration stubbed out.
#include <cassert>
class String;
#include "../firmware/lib/DEVICE/device.cpp"
#include "../firmware/src/rx-serial/devSerialIO.cpp"
#include "../firmware/src/rx-serial/SerialSUMD.cpp"

RxConfig::RxConfig() : m_config{} {}
void RxConfig::SetUID(uint8_t *) {}
RxConfig config;
connectionState_e connectionState = connected;
bool connectionHasModelMatch = true, teamraceHasModelMatch = true;
uint32_t ChannelData[CRSF_NUM_CHANNELS];
void SerialIO::setFailsafe(bool value) { failsafe = value; }
void SerialIO::processSerialInput() {}
void SerialIO::sendQueuedData(uint32_t) {}

struct Port : SerialIO
{
    Port() : SerialIO(&Serial, &Serial) {}
    bool immediate = false;
    bool available = false, missed = false, failsafeSeen = false;
    bool sendImmediateRC() override { return immediate; }
    void processBytes(uint8_t *, uint16_t) override {}
    uint32_t sendRCFrame(bool fresh, bool lost, uint32_t *channels) override
    {
        available = fresh;
        missed = lost;
        failsafeSeen = failsafe;
        if (fresh)
            assert(channels[6] == CRSF_CHANNEL_VALUE_2000);
        return 0;
    }
    void dispatch()
    {
        if (immediate)
            ::sendImmediateRC();
        else
            Serial0_device.timeout();
    }
};

Port port;
SerialIO *serialIO = &port;

struct Capture : HardwareSerial
{
    unsigned frames = 0;
    size_t write(const uint8_t *data, size_t size) override
    {
        assert(size == SUMD_FRAME_16CH_LEN && data[0] == 0xa8 && data[1] == 1 && data[2] == 16);
        ++frames;
        return size;
    }
};

static void testReconfiguration()
{
    Port immediate;
    immediate.immediate = true;
    serialIO = &immediate;
    for (auto &channel : ChannelData)
        channel = CRSF_CHANNEL_VALUE_MID;
    ChannelData[6] = CRSF_CHANNEL_VALUE_2000;

    device_affinity_t devices[] = {{&Serial0_device, 1}};
    devicesRegister(devices, 1);
    devicesInit();
    devicesStart();

    connectionState = connected;
    devicesTriggerEvent(EVENT_CONNECTION_CHANGED);
    devicesUpdate(0); // CRSF parks its timeout at DURATION_NEVER.
    devicesTriggerEvent(EVENT_CONFIG_SERIAL_CHANGE);
    devicesUpdate(1); // Config committed, but old driver still installed.

    Capture uart;
    SerialSUMD sumd(uart, uart);
    serialIO = &sumd;
    devicesTriggerEvent(EVENT_CONFIG_SERIAL_CHANGE); // Deferred replacement finished.
    crsfRCFrameAvailable();
    sendImmediateRC();
    assert(uart.frames == 0);
    devicesUpdate(102);
    assert(uart.frames == 1);
    crsfRCFrameAvailable();
    devicesUpdate(111);
    assert(uart.frames == 1);
    devicesUpdate(112);
    assert(uart.frames == 2);

    serialIO = &immediate;
    devicesTriggerEvent(EVENT_CONFIG_SERIAL_CHANGE);
    crsfRCFrameAvailable();
    devicesUpdate(113);
    assert(!immediate.available);
    sendImmediateRC();
    assert(immediate.available && !immediate.failsafeSeen);

    connectionState = disconnected;
    devicesTriggerEvent(EVENT_CONNECTION_CHANGED);
    devicesUpdate(114);
    Port replacement;
    serialIO = &replacement;
    devicesTriggerEvent(EVENT_CONFIG_SERIAL_CHANGE);
    devicesUpdate(215);
    assert(replacement.failsafeSeen && !replacement.available);
    serialIO = &port;
}

int main()
{
    Serial0_device.start();
    OtaUpdateSerializers(smWideOr8ch, OTA4_PACKET_SIZE);
    for (bool immediate : {false, true})
    {
        port.immediate = immediate;
        connectionState = connected;
        Serial0_device.event();
        for (auto &channel : ChannelData)
            channel = CRSF_CHANNEL_VALUE_MID;
        ChannelData[6] = CRSF_CHANNEL_VALUE_2000;
        assert(OtaIsChannelDataComplete(ChannelData));
        crsfRCFrameAvailable();
        crsfRCFrameMissed();
        // A re-sync or switch-mode change before the queued send.
        OtaResetChannelDataComplete();
        ChannelData[6] = CRSF_CHANNEL_VALUE_UNSET;
        port.dispatch();
        assert(!port.available && !port.missed);
        ChannelData[6] = CRSF_CHANNEL_VALUE_2000;
        port.dispatch();
        assert(!port.available && !port.missed); // flags were discarded
        crsfRCFrameAvailable();
        port.dispatch();
        assert(port.available && !port.missed);
        connectionHasModelMatch = false;
        crsfRCFrameAvailable();
        port.dispatch();
        assert(!port.available);
        connectionHasModelMatch = true;
        crsfRCFrameMissed();
        port.dispatch();
        assert(!port.available && port.missed);
        crsfRCFrameAvailable();
        connectionState = disconnected;
        Serial0_device.event();
        port.dispatch();
        assert(!port.available && port.failsafeSeen);
    }
    testReconfiguration();
    puts("RX serial: stale frames, CRSF/SUMD scheduling and replacement failsafe passed");
}
