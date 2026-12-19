#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "targets.h"
#include "OTA.h"

// AUTO_TUNE - RX-driven selection within the primary FHSS grid.
// Enabled by adding e.g. -DAUTO_TUNE="7,2400,2480,0,0" to user_defines.txt:
//   1: absolute channel CH1..CH16 (AUXn = CH(n+4)) controlling the mode,
//      0 = always off, >16 = always in AUTO mode
//   2/3: min/max frequency (MHz) of the first usable pool band
//   4/5: min/max frequency (MHz) of the second usable pool band (0,0 = unused)
// Low = base grid (CUSTOM_FREQ if configured), mid = adaptive, high = full pool.
// Build both ends with identical settings.
#if defined(AUTO_TUNE)

#define AUTOTUNE_SUBBANDS        24
#define AUTOTUNE_MASK_FULL       ((1UL << AUTOTUNE_SUBBANDS) - 1)
#define AUTOTUNE_APPLY_DELAY     24   // packets between mask issue and map switch
#define AUTOTUNE_MIN_SUBBANDS    4    // never hop on fewer sub-bands than this
#define AUTOTUNE_EVAL_PERIOD_MS  500  // how often the RX re-evaluates the mask
#define AUTOTUNE_LQ_BLOCK        50   // block a sub-band when its EMA LQ drops below this
#define AUTOTUNE_LQ_UNBLOCK      65   // re-admit only above this (hysteresis vs oscillation)
#define AUTOTUNE_MIN_DWELL_MS    5000 // minimum time between two mask switches
#define AUTOTUNE_MIN_SAMPLES     12   // samples needed before a sub-band may be blocked
#define AUTOTUNE_MAX_TLM_DENOM   16

// Parse the define, compute the pool mask and install the default map.
// Must run after FHSSrandomiseFHSSsequence(). TX and RX.
void AutoTune_Init();

// An outstanding apply nonce is invalid after re-synchronizing the clock.
void ICACHE_RAM_ATTR AutoTune_ResetPending();

// Apply a scheduled map switch when its nonce arrives.
// Call right before hopping, with the nonce of the upcoming packet. ISR-safe.
void ICACHE_RAM_ATTR AutoTune_MaybeApply(uint8_t nonce);

#if defined(TARGET_RX)
// Per-packet-slot quality accounting. Call once per timer tick (ISR-safe).
void ICACHE_RAM_ATTR AutoTune_RxSlot(bool packetReceived);

// Periodic evaluation from loop(): AUX mode, mask computation, scheduling.
void AutoTune_RxUpdate(uint32_t now);

// Fill an AUTOTUNE downlink packet when one is due. ISR-safe.
bool ICACHE_RAM_ATTR AutoTune_RxGetTelemetry(OTA_AutoTune_s *pkt);
void ICACHE_RAM_ATTR AutoTune_RxReceive(const OTA_AutoTune_s *pkt);
#endif

#if defined(TARGET_TX)
// Handle a received PACKET_TYPE_AUTOTUNE downlink packet. ISR-safe.
void ICACHE_RAM_ATTR AutoTune_TxReceive(const OTA_AutoTune_s *pkt);
bool ICACHE_RAM_ATTR AutoTune_TxGetReply(OTA_AutoTune_s *pkt, bool onSync);
#endif

#endif // AUTO_TUNE
