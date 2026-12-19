#pragma once

#include <string.h>
#include "common.h"
#include "crsf_protocol.h"
#include "crc.h"
#if defined(AUTO_TUNE)
#include "autotune.h"
#endif

namespace Zarnitsa
{
// Private extended frame for znstat.lua, on the local handset UART only.
// EdgeTX pops the type separately, then bytes starting at dest_addr.
constexpr auto pairStatsType = static_cast<crsf_frame_type_e>(0x76);
enum PairLink : uint8_t { down, unmatched, linked };
enum PairMap : uint8_t { unavailable, waiting, stale, baseOnly, basePool, pool,
                         firstOnly, secondOnly, alternating };

struct PairStatsFrame
{
    crsf_ext_header_t header;
    uint8_t magic[3];
    PairLink link;
    uint8_t rfMode, tlmDenom;
    PairMap map;
    uint8_t version, blocked, mask[3]; // mask in RX order, least significant byte first
    uint8_t ageHi, ageLo; // seconds since report, saturating at 65535
    uint8_t crc;
} PACKED;
static_assert(sizeof(PairStatsFrame) == 20, "znstat.lua expects 16 data bytes");

#if defined(AUTO_TUNE)
inline void addReport(PairStatsFrame &frame, const OTA_AutoTune_s &report, uint32_t ageMs,
                      uint32_t intervalUs)
{
    // Three missed heartbeats at the actual telemetry ratio. Even very slow
    // links must not be declared stale between normal map reports.
    const uint32_t deadline = 3U * AUTOTUNE_HEARTBEAT_SLOTS * frame.tlmDenom * intervalUs / 1000U;
    const uint16_t seconds = ageMs >= 65535000U ? 65535 : ageMs / 1000U;
    frame.ageHi = seconds >> 8;
    frame.ageLo = seconds;
    if (ageMs >= deadline)
    {
        frame.map = stale;
        return;
    }

    const bool hasMask = report.mask[0] || report.mask[1] || report.mask[2];
#if defined(CUSTOM_FREQ2)
    frame.map = !report.base ? alternating : hasMask ? secondOnly : firstOnly;
#else
    frame.map = !report.base ? pool : hasMask ? basePool : baseOnly;
#endif
    frame.version = report.version;
    frame.blocked = report.blocked;
    memcpy(frame.mask, report.mask, sizeof(frame.mask));
}
#endif

inline PairStatsFrame pairStats(const expresslrs_mod_settings_s &rate, PairLink link,
                               uint8_t denom, uint32_t sessionMs, GENERIC_CRC8 &crc)
{
    PairStatsFrame frame = {};
    frame.header = {CRSF_SYNC_BYTE, sizeof(frame) - 2, pairStatsType,
                    CRSF_ADDRESS_RADIO_TRANSMITTER, CRSF_ADDRESS_CRSF_TRANSMITTER};
    frame.magic[0] = 'Z';
    frame.magic[1] = 'N';
    frame.magic[2] = 1;
    frame.link = denom > 1 ? link : down;
    frame.rfMode = rate.enum_rate;
    frame.tlmDenom = denom;
#if defined(AUTO_TUNE)
    if (frame.link == linked && autoTuneConfig.channel)
    {
        frame.map = waiting;
        OTA_AutoTune_s report;
        uint32_t receivedMs;
        if (AutoTune_TxLastReport(report, receivedMs) && report.blocked <= AUTOTUNE_SUBBANDS)
        {
            const uint32_t now = millis();
            if (now - receivedMs < now - sessionMs)
                addReport(frame, report, now - receivedMs, rate.interval);
        }
    }
#else
    (void)sessionMs;
#endif
    frame.crc = crc.calc(reinterpret_cast<const uint8_t *>(&frame) + CRSF_TELEMETRY_TYPE_INDEX,
                         sizeof(frame) - 3);
    return frame;
}

bool readPairStats(PairStatsFrame &frame);
}
