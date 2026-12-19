// Drive the production RMT decoder, callbacks and RC publication with a fake clock.
#include <cassert>
#include "AutoDetect.h"
#include "PPMHandset.h"

Handset *handset;
uint32_t nowMs;
uint32_t ChannelData[CRSF_NUM_CHANNELS];
bool isArmed;

static rmt_item32_t items[CRSF_NUM_CHANNELS + 1];
static size_t length;
static bool installed, queued, borrowed;
static int rmtStops, resumes, stops, overrides, received;
static size_t channels;

void rmt_driver_install(int, int, int) { assert(!installed); installed = true; }
void rmt_rx_stop(int) { assert(installed && !borrowed); ++rmtStops; }
void rmt_driver_uninstall(int) { assert(installed && !borrowed); installed = false; }
void rmt_get_ringbuf_handle(int, RingbufHandle_t *rb) { *rb = items; }
void *xRingbufferReceive(RingbufHandle_t rb, size_t *bytes, int)
{
    assert(installed && !borrowed && rb == items);
    if (!queued)
        return nullptr;
    queued = false;
    borrowed = true;
    *bytes = length;
    return items;
}
void vRingbufferReturnItem(RingbufHandle_t rb, void *data)
{
    assert(borrowed && rb == items && data == items);
    borrowed = false;
}

// Stop at the UART boundary: the detector itself and its handoff are real.
void CRSFHandset::Begin() { assert(handset == this && !installed && RequestedRCpacketInterval == 7000); }
void CRSFHandset::End() {}
void CRSFHandset::handleInput() {}
void CRSFHandset::setPacketInterval(int32_t interval) { Handset::setPacketInterval(interval); }
void CRSFHandset::JustSentRFpacket() {}
void CRSFHandset::forwardMessage(const crsf_header_t *) {}
int CRSFHandset::getMinPacketInterval() const { return 1; }

static void deliver(size_t bytes)
{
    length = bytes;
    queued = true;
    handset->handleInput();
    assert(!queued && !borrowed);
}

static void checkSerial()
{
    AutoDetect detector;
    handset = &detector;
    handset->setPacketInterval(7000);
    handset->Begin();
    nowMs = UINT32_MAX - 500;
    for (int i = 0; i < 100; ++i)
        deliver(sizeof(*items));
    nowMs += 1001; // a real gap, across wrap, must discard the previous votes
    handset->handleInput();
    for (int i = 0; i < 100; ++i)
        deliver(sizeof(*items));
    assert(handset == &detector && installed);
    nowMs += 1000;
    handset->handleInput();
    deliver(sizeof(*items));
    auto *serial = dynamic_cast<CRSFHandset *>(handset);
    assert(serial && !installed && rmtStops == 1);
    delete serial;
}

static void frame(size_t count, bool arm)
{
    for (size_t i = 0; i < count; ++i)
        items[i] = {1200, uint16_t(4 * ((i == AUX1 && arm) ? 2000 : 1000) - 1200)};
    items[count] = {1200, 0}; // RMT end marker is not another channel
    deliver((count + 1) * sizeof(*items));
}

static void resume()
{
    assert(dynamic_cast<PPMHandset *>(handset) && resumes == stops);
#if defined(ZARNITSA_SLOW_LINK)
    Zarnitsa::RcFrame input;
    handset->readFromISR(input);
    assert(input.received == micros() && input.channels[AUX1] == BIT_to_CRSF(isArmed));
#endif
    ++resumes;
}

static void stop()
{
    assert(!isArmed && resumes == stops + 1);
    ++stops;
}

int main()
{
    checkSerial();
    AutoDetect detector;
    handset = &detector;
    handset->registerCallbacks(resume, stop);
    handset->setRcChannelsOverrideCallback([](uint32_t *, size_t n) { ++overrides; channels = n; });
    handset->setRCDataCallback([] { ++received; });
    handset->Begin();
    nowMs = 10;
    for (int i = 0; i < 100; ++i)
        deliver(0);
    handset->handleInput(); // idle poll during the first second must not erase votes
    assert(handset == &detector && !resumes);
    deliver(0);
    auto *ppm = dynamic_cast<PPMHandset *>(handset);
    assert(ppm && installed && rmtStops == 2);
#if defined(ZARNITSA_SLOW_LINK)
#if defined(ZN_SNAPSHOT)
    constexpr size_t minimum = 12;
#else
    constexpr size_t minimum = 5;
#endif
    for (size_t n = 0; n < minimum; ++n)
        frame(n, true);
    assert(!isArmed && !resumes && !received && !overrides && !handset->GetRCdataLastRecv());

    nowMs = UINT32_MAX - 520;
    frame(minimum, false);
    assert(!isArmed && resumes == 1 && received == 1 && channels == minimum);
    nowMs += 20;
    frame(16, true);
    assert(isArmed && resumes == 1 && received == 2 && channels == 16);
    const uint32_t last = micros();
    nowMs += 1000; // cross millis() wrap; short frames must not refresh the watchdog
    frame(minimum - 1, false);
    assert(isArmed && !stops && received == 2 && overrides == 2);
    assert(handset->GetRCdataLastRecv() == last);
    ++nowMs;
    frame(minimum - 1, true);
    frame(4, true);
    handset->handleInput();
    assert(!isArmed && stops == 1 && resumes == 1 && received == 2 && overrides == 2);
    assert(handset->GetRCdataLastRecv() == last);

    ++nowMs;
    frame(minimum, false);
    assert(!isArmed && resumes == 2 && received == 3 && handset->GetRCdataLastRecv() == micros());
    nowMs = 0; // a valid frame at exactly zero must still time out
    frame(minimum, true);
    assert(isArmed && resumes == 2 && received == 4);
    nowMs = 1001;
    handset->handleInput();
    assert(!isArmed && stops == 2);
    frame(minimum, true);
    assert(isArmed && resumes == 3 && received == 5 && overrides == 5);
#else
    // Legacy surface controllers can supply fewer than five channels.
    assert(resumes == 1);
    frame(0, false);
    assert(!received && !overrides);
    frame(1, false);
    frame(4, false);
    assert(isArmed && received == 2 && resumes == 1);
    frame(5, false);
    assert(!isArmed && received == 3);
#endif
    handset->End();
    assert(!installed);
    delete ppm;
}
