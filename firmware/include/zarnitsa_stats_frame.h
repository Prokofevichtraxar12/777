#pragma once

#include "crsf_protocol.h"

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

bool readPairStats(PairStatsFrame &frame);
}
