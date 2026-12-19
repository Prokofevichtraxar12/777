#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "targets.h"
#include "OTA.h"

// AUTO_TUNE - automatic control-frequency retuning for a matched TX/RX pair.
// Enabled by adding e.g. -DAUTO_TUNE="7,2100,2700,0,0" to user_defines.txt:
//   1: absolute channel CH1..CH16 (AUXn = CH(n+4)) controlling the mode,
//      0 = always off, >16 = always in AUTO mode
//   2/3: min/max frequency (MHz) of the first usable pool band
//   4/5: min/max frequency (MHz) of the second usable pool band (0,0 = unused)
// Channel positions: low = CUSTOM_FREQ or stock grid, mid = adaptive,
//                    high = force the complete configured pool.
// The define must be identical on TX and RX.
#if defined(AUTO_TUNE)

#define AUTOTUNE_SUBBANDS        24
#define AUTOTUNE_MASK_FULL       ((1UL << AUTOTUNE_SUBBANDS) - 1)
#define AUTOTUNE_BASE            (1UL << AUTOTUNE_SUBBANDS) // restrict to base channels
#define AUTOTUNE_APPLY_DELAY     24   // slots from the first proposal
#define AUTOTUNE_ACK_WINDOW      12   // allow time for repeated confirmations
#define AUTOTUNE_MAX_DENOM       16
#define AUTOTUNE_MIN_SUBBANDS    4    // never hop on fewer sub-bands than this
#define AUTOTUNE_EVAL_PERIOD_MS  500  // how often the RX re-evaluates the mask
#define AUTOTUNE_RECOVER_MS      30000 // try one blocked sub-band at a time
#define AUTOTUNE_LQ_BLOCK        50   // block a sub-band when its EMA LQ drops below this
#define AUTOTUNE_LQ_UNBLOCK      65   // re-admit only above this (hysteresis vs oscillation)
#define AUTOTUNE_MIN_DWELL_MS    5000 // minimum time between two mask switches
#if defined(ZARNITSA_SLOW_LINK)
#define AUTOTUNE_MIN_SAMPLES     6    // three full hops; EMA falls below 50 after six misses
#else
#define AUTOTUNE_MIN_SAMPLES     12
#endif
#define AUTOTUNE_BURST_SENDS     3    // interleaved with regular traffic
#define AUTOTUNE_HEARTBEAT_SLOTS 32   // telemetry slots between mask heartbeats

static_assert(AUTOTUNE_APPLY_DELAY < 128 && AUTOTUNE_ACK_WINDOW <= AUTOTUNE_APPLY_DELAY,
              "Scheduled switch must be within half a nonce cycle");

enum AutoTuneKind : uint8_t { AT_REPORT, AT_PROPOSE, AT_CONFIRM };

typedef struct {
    uint8_t  channel;      // 1-based RC channel, 0 = off, >16 = always AUTO
    uint16_t freqMin[2];   // MHz
    uint16_t freqMax[2];   // MHz
} autotune_config_t;

extern autotune_config_t autoTuneConfig;

// Parse the define, compute the pool mask and install the default map.
// Must run after FHSSrandomiseFHSSsequence(). TX and RX.
void AutoTune_Init();

// Refresh per-hop data after a session reseed, without resetting the active map.
void ICACHE_RAM_ATTR AutoTune_SequenceChanged();

// A nonce discontinuity invalidates a timed transaction, not the active map.
void ICACHE_RAM_ATTR AutoTune_ResetLink();

// Apply a scheduled map switch when its nonce arrives.
// Call right before hopping, with the nonce of the upcoming packet. ISR-safe.
void ICACHE_RAM_ATTR AutoTune_MaybeApply(uint8_t nonce);

#if defined(TARGET_RX)
void ICACHE_RAM_ATTR AutoTune_RxSlot(bool packetReceived, bool telemetrySlot);
#if defined(ZARNITSA_SLOW_LINK)
// Instantaneous RSSI while listening between packets, not the wanted signal.
void ICACHE_RAM_ATTR AutoTune_RxNoise(int8_t dbm);
#endif

// Periodic evaluation from loop(): AUX mode, mask computation, scheduling.
void AutoTune_RxUpdate(uint32_t now);

// Fill an AUTOTUNE downlink packet when one is due. ISR-safe.
bool ICACHE_RAM_ATTR AutoTune_RxGetTelemetry(OTA_AutoTune_s *pkt);
void ICACHE_RAM_ATTR AutoTune_RxConfirm(const OTA_AutoTune_s *pkt);
#endif

#if defined(TARGET_TX)
// Let a scheduled map reach its common boundary before restarting the nonce.
bool ICACHE_RAM_ATTR AutoTune_TxPending();
// Handle a received PACKET_TYPE_AUTOTUNE downlink packet. ISR-safe.
void ICACHE_RAM_ATTR AutoTune_TxReceive(const OTA_AutoTune_s *pkt);
bool ICACHE_RAM_ATTR AutoTune_TxGetConfirmation(OTA_AutoTune_s *pkt);
void ICACHE_RAM_ATTR AutoTune_TxConfirmationSent();
#if defined(ZARNITSA_SLOW_LINK)
// Last validated RX report, independent of the local map and pending transaction.
bool AutoTune_TxLastReport(OTA_AutoTune_s &report, uint32_t &receivedMs);
#endif
#endif

#endif // AUTO_TUNE
