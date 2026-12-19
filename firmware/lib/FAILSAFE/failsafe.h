#pragma once

#include <stdint.h>
#include "targets.h"

// FAILSAFE (MILELRS-style two-stage failsafe, RX only)
// Config: -DFAILSAFE="ch,delay,c1,v1,c2,v2,c3,v3,c4,v4"
//   ch    - absolute control channel CH1..CH16 (AUXn = CH(n+4)), 0 = disabled:
//           low = failsafe never engages (FC failsafe handles it),
//           mid = engage on link loss, high = force stage 2 (bench test)
//   delay - stage 1 (hold last values) duration in ms before stage 2
//   cN/vN - up to 4 channel overrides applied at stage 2:
//           cN = absolute channel CH1..CH16 (0 = pair unused),
//           vN = 988..2012 absolute us, or -900..900 delta from the last value

#if defined(FAILSAFE)

#define FAILSAFE_MAX_OVERRIDES   4
#define FAILSAFE_HOLD_START_MS   250  // silence before stage 1 engages

typedef struct
{
    uint8_t  channel;      // control channel, 0 = disabled
    uint32_t delayMs;      // stage 1 -> stage 2 delay
    uint8_t  ovrChannel[FAILSAFE_MAX_OVERRIDES];
    int16_t  ovrValue[FAILSAFE_MAX_OVERRIDES];
} failsafe_config_t;

extern failsafe_config_t failsafeConfig;

void Failsafe_Init();
// Live RC frame is about to be sent: remember the sticks and, in the
// forced-high test position, overlay stage 2 onto this frame.
void ICACHE_RAM_ATTR Failsafe_BeforeSend(uint32_t now);
void Failsafe_Update(uint32_t now);

#else

static inline void Failsafe_Init() {}
static inline void ICACHE_RAM_ATTR Failsafe_BeforeSend(uint32_t now) {}
static inline void Failsafe_Update(uint32_t now) {}

#endif
