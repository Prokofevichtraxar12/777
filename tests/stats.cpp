// Build via tests/stats.sh. Exercise TX receipt and the exact UART frame.
#include <cassert>
#include "targets.h"
static uint32_t nowMs = 100;
#define millis() nowMs
#include "zarnitsa_stats.h"
#if defined(AUTO_TUNE)
#include "autotune.cpp"
bool InBindingMode, FHSSusePrimaryFreqBand = true, FHSSuseDualBand;
bool FHSSremapActive, FHSSprobeActive;
uint8_t FHSSchannelRemap[FHSS_SEQUENCE_LEN];
#endif

int main()
{
    using namespace Zarnitsa;
    GENERIC_CRC8 crc(CRSF_CRC_POLY);
    expresslrs_mod_settings_s rate = {};
    rate.enum_rate = RATE_ZARNITSA_7HZ;
    rate.interval = periodUs(7);
    uint32_t sessionMs = nowMs - 1;
    auto snapshot = [&]() { return pairStats(rate, linked, 4, sessionMs, crc); };
    assert(pairStats(rate, linked, 1, sessionMs, crc).link == down);
    assert(snapshot().map == unavailable);
#if defined(AUTO_TUNE)
    autoTuneConfig.channel = 17;
    assert(snapshot().map == waiting);
    poolMask = AUTOTUNE_MASK_FULL;
    syncBit = 1;
    activeMask = AUTOTUNE_BASE;
    preferredPlan = AUTOTUNE_BASE | poolMask;
    OTA_AutoTune_s pkt = {};
    pkt.kind = AT_REPORT;
    pkt.base = 1;
    pkt.applyNonce = 8;
    AutoTune_TxReceive(&pkt);
#if defined(CUSTOM_FREQ2)
    assert(snapshot().map == firstOnly);
    memset(pkt.mask, 255, 3);
    AutoTune_TxReceive(&pkt);
    assert(snapshot().map == secondOnly && snapshot().blocked == 0);
    pkt.base = 0;
    AutoTune_TxReceive(&pkt);
    assert(snapshot().map == alternating && snapshot().blocked == 0);
#else
    assert(snapshot().map == baseOnly);
    memset(pkt.mask, 255, 3);
    AutoTune_TxReceive(&pkt);
    assert(snapshot().map == basePool);
    pkt.base = 0;
    pkt.mask[0] = 0xFD;
    pkt.mask[1] = 0xEF;
    pkt.blocked = 2;
    pkt.version = 15;
    pkt.kind = AT_PROPOSE;
    AutoTune_TxReceive(&pkt);
    OTA_AutoTune_s ack;
    assert(AutoTune_TxGetConfirmation(&ack));
    AutoTune_TxConfirmationSent();
    AutoTune_MaybeApply(pkt.applyNonce);
    assert(snapshot().map == basePool && snapshot().version == 0);

    pkt.kind = AT_REPORT;
    pkt.applyNonce = 0; // invalid lead
    AutoTune_TxReceive(&pkt);
    assert(snapshot().map == basePool);
    pkt.applyNonce = 8;
    activeMask = AUTOTUNE_BASE; // duplicate heartbeats during a pending repair
    AutoTune_TxReceive(&pkt);
    nowMs += 5000;
    AutoTune_TxReceive(&pkt);
    nowMs += 12000;
    const auto frame = snapshot();
    // Cross-check this same EdgeTX Pop vector in stats.lua.
    const uint8_t expected[] = {0xC8, 18, 0x76, 0xEA, 0xEE, 'Z', 'N', 1, 2, 42, 4,
                                5, 15, 2, 0xFD, 0xEF, 0xFF, 0, 12};
    assert(!memcmp(&frame, expected, sizeof(expected)));
    assert(frame.crc == crc.calc(expected + 2, sizeof(expected) - 2));
    assert(pairStats(rate, unmatched, 4, sessionMs, crc).map == unavailable);
    assert(pairStats(rate, down, 4, sessionMs, crc).map == unavailable);
    assert(pairStats(rate, linked, 4, nowMs, crc).map == waiting);
    nowMs += 43000;
    assert(snapshot().map == stale && snapshot().ageLo == 55 && !snapshot().mask[0]);
    nowMs += 65535000U;
    assert(snapshot().ageHi == 255 && snapshot().ageLo == 255);
    sessionMs = UINT32_MAX - 2000;
    nowMs = UINT32_MAX - 999;
    AutoTune_TxReceive(&pkt);
    nowMs = 1000;
    assert(snapshot().map == pool && snapshot().ageLo == 2);
#endif
#endif
}
