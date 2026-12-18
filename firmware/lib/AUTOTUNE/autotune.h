#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "targets.h"
#include "OTA.h"

// AUTO_TUNE - automatic control-frequency retuning (MILELRS-compatible).
// Enabled by adding e.g. -DAUTO_TUNE="7,2400,2480,0,0" to user_defines.txt:
//   1: absolute channel CH1..CH16 (AUXn = CH(n+4)) controlling the mode,
//      0 = always off, >16 = always in AUTO mode
//   2/3: min/max frequency (MHz) of the first usable pool band
//   4/5: min/max frequency (MHz) of the second usable pool band (0,0 = unused)
// Channel positions: low = restrict hopping to the pool bands,
//                    mid = AUTO (jammed sub-bands are avoided),
//                    high = force the whole regulatory domain.
// The define must be identical on TX and RX.
#if defined(AUTO_TUNE)

#define AUTOTUNE_SUBBANDS        24   // sub-bands per FHSS domain (MILELRS uses 24)
#define AUTOTUNE_MASK_FULL       ((1UL << AUTOTUNE_SUBBANDS) - 1)
#define AUTOTUNE_APPLY_DELAY     24   // packets between mask issue and map switch
#define AUTOTUNE_MIN_SUBBANDS    4    // never hop on fewer sub-bands than this
#define AUTOTUNE_EVAL_PERIOD_MS  500  // how often the RX re-evaluates the mask
#define AUTOTUNE_RECOVER_MS      30000 // re-probe all blocked sub-bands after this
#define AUTOTUNE_LQ_BLOCK        50   // block a sub-band when its EMA LQ drops below this
#define AUTOTUNE_LQ_UNBLOCK      65   // re-admit only above this (hysteresis vs oscillation)
#define AUTOTUNE_MIN_DWELL_MS    5000 // minimum time between two mask switches
#define AUTOTUNE_MIN_SAMPLES     12   // samples needed before a sub-band may be blocked
#define AUTOTUNE_BURST_SENDS     6    // telemetry sends right after a mask change
#define AUTOTUNE_HEARTBEAT_SLOTS 32   // telemetry slots between mask heartbeats

typedef struct {
    uint8_t  channel;      // 1-based RC channel, 0 = off, >16 = always AUTO
    uint16_t freqMin[2];   // MHz
    uint16_t freqMax[2];   // MHz
} autotune_config_t;

extern autotune_config_t autoTuneConfig;

// Parse the define, compute the pool mask and install the default map.
// Must run after FHSSrandomiseFHSSsequence(). TX and RX.
void AutoTune_Init();

// Install FHSSchannelRemap from a 24-bit sub-band mask (deterministic).
void ICACHE_RAM_ATTR AutoTune_BuildChannelMap(uint32_t mask);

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
#endif

#if defined(TARGET_TX)
// Handle a received PACKET_TYPE_AUTOTUNE downlink packet. ISR-safe.
void ICACHE_RAM_ATTR AutoTune_TxReceive(const OTA_AutoTune_s *pkt);
#endif

#endif // AUTO_TUNE
