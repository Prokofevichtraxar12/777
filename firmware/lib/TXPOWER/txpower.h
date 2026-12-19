#pragma once

#include <stdint.h>

// TX_POWER (MILELRS-style switch-driven TX power, TX module only)
// Config: -DTX_POWER="ch,p1,p2,p3,p4,p5,p6"
//   ch      - absolute control channel CH1..CH16 (AUXn = CH(n+4)), 0 = disabled
//   p1..p6  - power in mW per switch position; the number of positions is the
//             count of values before the first 0 (e.g. "100,-1000,2000,0,0,0"
//             is a 3-position switch). Negative = dynamic power capped at
//             abs(value) mW (enable Dynamic Power in the LUA script for that;
//             keep it off for fixed values).

#if defined(TX_POWER)

#define TXPOWER_MAX_POSITIONS 6
#define TXPOWER_UPDATE_MS     250

typedef struct
{
    uint8_t channel;                     // 0 = disabled
    uint8_t posCount;                    // detected switch positions (2..6)
    int16_t powerMw[TXPOWER_MAX_POSITIONS];
} txpower_config_t;

extern txpower_config_t txPowerConfig;

void TxPower_Init();
void TxPower_Update(uint32_t now);

#else

static inline void TxPower_Init() {}
static inline void TxPower_Update(uint32_t now) {}

#endif
