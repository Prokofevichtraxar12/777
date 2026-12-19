#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "targets.h"

// ZARNITSA_SESSION_LINK - per-session FHSS/CRC reseeding for a matched TX/RX pair.
//
// The bind UID still derives the rendezvous layer (initial hop sequence, FLRC
// sync word, CRC initializer) so a pair can always find each other after boot
// or a link loss. Once connected, the TX draws a random 32-bit session nonce
// and schedules a coordinated switch: both sides reseed the FHSS sequence,
// the software CRC initializer and (on FLRC rates) the radio sync word/CRC
// seed from mix(UID, sessionNonce) at an agreed OtaNonce. On sustained loss
// both sides fall back to the UID rendezvous layer. A brief telemetry-only
// outage need not interrupt an otherwise working control link.
//
// Changing the schedule is not authentication. The receiver waits for
// a matching commit before leaving the common rendezvous sequence.
//
// The negotiation rides in PACKET_TYPE_AUTOTUNE packets with kind
// SESSIONLINK_PKT_KIND, reusing the OTA_AutoTune_s layout:
//   version:4  = OTA_VERSION_ID (mismatched peers reject the packet)
//   kind:3     = SESSIONLINK_PKT_KIND
//   applyNonce = OtaNonce at which both sides switch
//   mask[3]+blocked = session nonce, little-endian
#include "OTA.h"

#define SESSIONLINK_PKT_KIND 4
#define SESSIONLINK_COMMIT_KIND 5

#if defined(ZARNITSA_SESSION_LINK)

// Radio reseed callback, registered by the main unit. Called from ISR context
// after every reseed (session apply AND fallback to the UID rendezvous) so
// FLRC hardware sync word/CRC seed track the active layer.
typedef void (*SessionLinkRadioApplyCb)(uint32_t seed, uint16_t crcInit);
void SessionLink_SetRadioApplyCallback(SessionLinkRadioApplyCb cb);

// Connection-state hooks (ISR-safe)
void ICACHE_RAM_ATTR SessionLink_OnLinkDown();    // disconnect/tentative: drop session, back to UID rendezvous
void ICACHE_RAM_ATTR SessionLink_TxArmRequest();  // connected: ask the loop to arm a fresh session

// TX side
void SessionLink_TxUpdate();                                 // call from loop()
bool ICACHE_RAM_ATTR SessionLink_TxGetPacket(OTA_AutoTune_s *pkt);
void ICACHE_RAM_ATTR SessionLink_TxPacketSent();
void ICACHE_RAM_ATTR SessionLink_TxReceive(const OTA_AutoTune_s *pkt);

// RX side
void ICACHE_RAM_ATTR SessionLink_RxReceive(const OTA_AutoTune_s *pkt);
bool ICACHE_RAM_ATTR SessionLink_RxGetTelemetry(OTA_AutoTune_s *pkt);

// RX: declare whether this unit may encrypt (false in gemini mode, where
// telemetry spans two different payloads over one slot IV). Default true.
void SessionLink_SetCryptoCapable(bool capable);

// Both sides: call from the FHSS hop handler with the current OtaNonce
void ICACHE_RAM_ATTR SessionLink_MaybeApply(uint8_t nonce);

// Both sides: call after Radio.Config in SetRFLinkRate. Config rewrites the
// FLRC sync word/CRC seed from the UID; this puts the session values back.
void ICACHE_RAM_ATTR SessionLink_RadioReapply();

bool ICACHE_RAM_ATTR SessionLink_IsActive();

// Pure helpers, exposed for unit tests
uint32_t SessionLink_MixSeed(uint32_t uidSeed, uint32_t sessionNonce);
uint16_t SessionLink_CrcXor(uint32_t sessionSeed);

#endif // ZARNITSA_SESSION_LINK
