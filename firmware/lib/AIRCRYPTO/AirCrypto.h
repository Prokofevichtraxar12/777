#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "targets.h"

// ZARNITSA_AIR_CRYPTO - AES-128-CTR encryption of OTA packet payloads on the
// session layer (ZARNITSA_SESSION_LINK).
//
// The rendezvous layer (initial connect, binding, sync packets) stays
// plaintext so a pair can always find each other and so mixed old/new pairs
// keep working. When the session negotiation (SESSIONLINK_PKT_KIND packets)
// completes with the crypto flag agreed by both sides, every non-SYNC packet
// payload is XORed with an AES-128-CTR keystream:
//
//   key  = AES-128-ECB(airKey, sessionNonce || "ZARNITSA-AIR")
//          airKey is 16 bytes stored on the chip. The hop UID is not an input.
//   IV   = cryptoSlot (32-bit LE) || ivEpoch (8-bit), zero-padded.
//          cryptoSlot = 0 at the session apply slot and tracks every OtaNonce
//          delta on both sides; ivEpoch bumps on every backwards delta (rate
//          change nonce reset), so a (key, IV) pair never recurs in a session
//
// Byte 0 (packet type + crcHigh) and the CRC bytes stay in the clear. While
// crypto is active the software CRC validator binds the full counter
// (fold(cryptoSlot) instead of OtaNonce), so any layer or counter mismatch
// fails the CRC and the packet is dropped - decrypted garbage can never
// reach the FC. A desynced pair loses the link, falls back to the UID
// rendezvous and negotiates a fresh session (the board is never bricked by
// a crypto mismatch; WiFi/UART recovery is untouched).
//
// The hop UID still selects the FHSS sequence and is partly visible in SYNC.
// It does not derive the session key. With no air key stored, SessionStart
// stays inactive and the receiver does not forward channels.

#include "OTA.h"

#if defined(ZARNITSA_AIR_CRYPTO)

// Session lifecycle, called by SessionLink (ISR context). The initiator
// applies one slot before its own OtaNonce reaches atNonce, so the packet it
// may still send in the apply tick would reuse IV 0; alternateFirstIv marks
// that single packet with a reserved IV byte instead (the peer drops it: it
// has not applied yet, so the IV choice only matters for recorded traffic).
void ICACHE_RAM_ATTR AirCrypto_SetKey(const uint8_t airKey[16]);
bool ICACHE_RAM_ATTR AirCrypto_HasKey();
void ICACHE_RAM_ATTR AirCrypto_SessionStart(uint32_t sessionNonce, uint8_t atNonce, bool alternateFirstIv);
void ICACHE_RAM_ATTR AirCrypto_SessionStop();

// Call at every OtaNonce mutation site with the new value. Tracks the
// 32-bit slot counter across wraps and RX sync-packet corrections.
void ICACHE_RAM_ATTR AirCrypto_NonceSync(uint8_t newNonce);

// Encrypt/decrypt (CTR is symmetric) the payload region of a packet in
// place. No-op when crypto is off, for SYNC packets and in binding mode.
void ICACHE_RAM_ATTR AirCrypto_CryptPacket(OTA_Packet_s *pkt);

bool ICACHE_RAM_ATTR AirCrypto_IsActive();

// Strong override of the weak hook in OTA.cpp: while crypto is active the
// CRC validator binds the slot counter, otherwise OtaNonce is used.
uint16_t ICACHE_RAM_ATTR OtaCrcSlotValidator();

// Pure helpers, exposed for unit tests
void ICACHE_RAM_ATTR AirCrypto_DeriveKey(const uint8_t airKey[16], uint32_t sessionNonce, uint8_t keyOut[16]);
void ICACHE_RAM_ATTR AirCrypto_Aes128EncryptBlock(const uint8_t keySchedule[176], const uint8_t in[16], uint8_t out[16]);
void ICACHE_RAM_ATTR AirCrypto_KeySchedule(const uint8_t key[16], uint8_t scheduleOut[176]);

#endif // ZARNITSA_AIR_CRYPTO
