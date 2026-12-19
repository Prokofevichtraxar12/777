#include "SessionLink.h"

#if defined(ZARNITSA_SESSION_LINK)

#include "OTA.h"
#include "FHSS.h"
#include "device.h" // PlatformIO does not discover this through include/common.h
#include "common.h"
#include "options.h"
#include "logging.h"
#if defined(AUTO_TUNE)
#include "autotune.h"
#endif
#if defined(ZARNITSA_AIR_CRYPTO)
#include "AirCrypto.h"
#endif

#if defined(PLATFORM_ESP32)
#include <esp_system.h>
#elif defined(PLATFORM_ESP8266)
#include <osapi.h>
#endif

// Slots between arming and the coordinated switch. Must leave room for the
// burst to reach the RX at least once before applyNonce comes around.
#define SESSIONLINK_APPLY_DELAY 24
// How many DataUl slots the TX may spend repeating the session packet.
#define SESSIONLINK_BURST_SENDS 24
// Failed handshakes per connection before the TX gives up and stays on the
// rendezvous layer (e.g. the RX runs older firmware without this feature).
#define SESSIONLINK_MAX_RETRIES 4

static uint32_t pendingNonce;  // session nonce waiting to be applied
static uint32_t activeSeed;    // seed of the layer currently in use
static uint8_t applyNonce;     // OtaNonce at which both sides switch
static bool pending;           // a switch is scheduled
static volatile bool active;   // published by the hop ISR, queried by the main loop
static bool initiator;         // this side armed the switch (TX role)
static uint8_t sendsLeft;      // TX: repeats left
static bool confirmed;         // TX: the RX echoed the packet back
static bool committed;         // TX sent / RX received the matching commit
static bool armRequested;      // TX: the loop should arm a fresh session
static uint8_t txRetries;      // TX: failed handshakes on this connection
// Session packets reuse the AUTO_TUNE base bit: the TX
// offers payload encryption, the RX echoes the bit only if it will encrypt
static bool wantCrypto;        // TX: offer encryption on the next arm
static bool pendingCrypto;     // RX: the offered switch includes encryption
static bool confirmedCrypto;   // TX: the RX agreed to encrypt
static bool cryptoCapable = true; // RX: false when local mode forbids crypto (gemini)

// Gemini telemetry spans two different payloads over the same slot; the slot
// IV could only be reused (keystream reuse) or made ambiguous (the receiving
// side cannot tell which copy arrived). Single-radio targets never set this.
void SessionLink_SetCryptoCapable(bool capable)
{
    cryptoCapable = capable;
}

static SessionLinkRadioApplyCb radioApplyCb;

void SessionLink_SetRadioApplyCallback(SessionLinkRadioApplyCb cb)
{
    radioApplyCb = cb;
}

uint32_t SessionLink_MixSeed(uint32_t uidSeed, uint32_t sessionNonce)
{
    // splitmix32 finalizer: deterministic, well distributed for nearby nonces
    uint32_t x = sessionNonce;
    x ^= x >> 16;
    x *= 0x7FEB352DU;
    x ^= x >> 15;
    x *= 0x846CA68BU;
    x ^= x >> 16;
    return uidSeed ^ x;
}

uint16_t SessionLink_CrcXor(uint32_t sessionSeed)
{
    return (uint16_t)(sessionSeed ^ (sessionSeed >> 16));
}

// Reseed FHSS + CRC, preserving the hop index so both sides stay aligned on
// the new sequence. crcXor is 0 for the UID rendezvous layer. ISR context.
static void ICACHE_RAM_ATTR reseed(uint32_t seed, uint16_t crcXor)
{
#if defined(ZARNITSA_SLOW_LINK)
    // The grid is fixed at boot. Do not reset FHSSptr, touch flash-resident
    // domain strings or rebuild the Lua version label from the hop ISR.
    Zarnitsa::buildSequence(seed, FHSSsequence);
#else
    const uint8_t idx = FHSSgetCurrIndex();
    FHSSrandomiseFHSSsequence(seed);
    FHSSsetCurrIndex(idx);
#endif
#if defined(AUTO_TUNE)
    AutoTune_SequenceChanged();
#endif
    OtaUpdateCrcInitFromUid();
    OtaCrcInitializer ^= crcXor;
    activeSeed = seed;
    if (radioApplyCb)
    {
        radioApplyCb(seed, OtaCrcInitializer);
    }
}

// Radio.Config rewrites the FLRC sync word/CRC seed from the UID on every
// rate change; put the session values back if the session layer is in use.
void ICACHE_RAM_ATTR SessionLink_RadioReapply()
{
    if (active && radioApplyCb)
    {
        radioApplyCb(activeSeed, OtaCrcInitializer);
    }
}

static void ICACHE_RAM_ATTR clearState()
{
    pending = false;
    active = false;
    initiator = false;
    confirmed = false;
    committed = false;
    armRequested = false;
    sendsLeft = 0;
    txRetries = 0;
    pendingCrypto = false;
    confirmedCrypto = false;
}

void ICACHE_RAM_ATTR SessionLink_OnLinkDown()
{
    const bool wasActive = active;
    clearState();
#if defined(ZARNITSA_AIR_CRYPTO)
    if (AirCrypto_IsActive())
    {
        AirCrypto_SessionStop();
    }
#endif
    if (wasActive)
    {
        // Back to the UID rendezvous layer so the pair can find each other
        reseed(OtaGetUidSeed(), 0);
    }
}

void ICACHE_RAM_ATTR SessionLink_TxArmRequest()
{
    if (!active)
        armRequested = true;
}

static uint32_t platformEntropy()
{
#if defined(UNIT_TEST)
    extern uint32_t sessionlink_test_entropy;
    return sessionlink_test_entropy;
#elif defined(PLATFORM_ESP32)
    return esp_random();
#elif defined(PLATFORM_ESP8266)
    return os_random();
#else
    return 0x9E3779B9U;
#endif
}

void SessionLink_TxUpdate()
{
    if (!armRequested)
    {
        return;
    }
    armRequested = false;
    // Airport never carries session packets (its branch wins the arbitration),
    // so arming there would desync the link at applyNonce
    if (InBindingMode || connectionState != connected || firmwareOptions.is_airport)
    {
        return;
    }
    pendingNonce = platformEntropy();
    if (pendingNonce == 0)
    {
        pendingNonce = 0xA5A5A5A5U;
    }
#if defined(ZARNITSA_AIR_CRYPTO)
    wantCrypto = true;
#else
    wantCrypto = false;
#endif
    applyNonce = OtaNonce + SESSIONLINK_APPLY_DELAY;
    active = false;
    initiator = true;
    confirmed = false;
    committed = false;
    confirmedCrypto = false;
    sendsLeft = SESSIONLINK_BURST_SENDS;
    pending = true;
    DBGLN("SessionLink: armed, apply at nonce %u", applyNonce);
}

static void ICACHE_RAM_ATTR packSession(OTA_AutoTune_s *pkt)
{
    pkt->version = OTA_VERSION_ID;
    pkt->kind = SESSIONLINK_PKT_KIND;
    // The initiator offers encryption, the peer echoes the offer only when
    // it can take it; an older peer always echoes 0 and gets a plaintext
    // session, so mixed pairs never lose the link over crypto
    pkt->base = (initiator ? wantCrypto : pendingCrypto) ? 1 : 0;
    pkt->applyNonce = applyNonce;
    pkt->mask[0] = (uint8_t)pendingNonce;
    pkt->mask[1] = (uint8_t)(pendingNonce >> 8);
    pkt->mask[2] = (uint8_t)(pendingNonce >> 16);
    pkt->blocked = (uint8_t)(pendingNonce >> 24);
}

static uint32_t ICACHE_RAM_ATTR unpackNonce(const OTA_AutoTune_s *pkt)
{
    return (uint32_t)pkt->mask[0]
         | ((uint32_t)pkt->mask[1] << 8)
         | ((uint32_t)pkt->mask[2] << 16)
         | ((uint32_t)pkt->blocked << 24);
}

static bool ICACHE_RAM_ATTR isSessionPacket(const OTA_AutoTune_s *pkt)
{
    return pkt->kind == SESSIONLINK_PKT_KIND && pkt->version == OTA_VERSION_ID;
}

bool ICACHE_RAM_ATTR SessionLink_TxGetPacket(OTA_AutoTune_s *pkt)
{
    if (!pending || !initiator || sendsLeft == 0)
    {
        return false;
    }
    packSession(pkt);
    if (confirmed)
    {
        pkt->kind = SESSIONLINK_COMMIT_KIND;
        pkt->base = confirmedCrypto;
    }
    return true;
}

void ICACHE_RAM_ATTR SessionLink_TxPacketSent()
{
    // Called only after LBT. A suppressed final message is not a commit.
    if (!pending || !initiator || !sendsLeft)
        return;
    --sendsLeft;
    if (confirmed)
        committed = true;
}

void ICACHE_RAM_ATTR SessionLink_TxReceive(const OTA_AutoTune_s *pkt)
{
    if (!pending || !initiator || confirmed || !isSessionPacket(pkt))
    {
        return;
    }
    if (unpackNonce(pkt) == pendingNonce && pkt->applyNonce == applyNonce)
    {
        // Repeat the commit in up to three service slots. If every echo
        // was lost neither side will switch, even with a long RX timeout.
        confirmedCrypto = pkt->base;
        sendsLeft = 3;
        confirmed = true;
    }
}

void ICACHE_RAM_ATTR SessionLink_RxReceive(const OTA_AutoTune_s *pkt)
{
    if (pkt->kind == SESSIONLINK_COMMIT_KIND)
    {
        if (pending && !initiator && pkt->version == OTA_VERSION_ID &&
            pkt->applyNonce == applyNonce && unpackNonce(pkt) == pendingNonce &&
            pkt->base == pendingCrypto && (int8_t)(applyNonce - OtaNonce) > 0)
            committed = true;
        return;
    }
    if (!isSessionPacket(pkt))
    {
        return;
    }
    // Only a switch strictly in the future is actionable. This also rejects
    // replayed packets from earlier sessions, which would otherwise steer
    // the RX onto a stale layer the TX is not on.
    if ((int8_t)(pkt->applyNonce - OtaNonce) <= 0)
    {
        return;
    }
    if (committed || active)
        return;
    pendingNonce = unpackNonce(pkt);
    applyNonce = pkt->applyNonce;
#if defined(ZARNITSA_AIR_CRYPTO)
    pendingCrypto = pkt->base && cryptoCapable;
#else
    pendingCrypto = false;
#endif
    pending = true;
}

bool ICACHE_RAM_ATTR SessionLink_RxGetTelemetry(OTA_AutoTune_s *pkt)
{
    // Release telemetry slots as soon as the commit arrives.
    if (!pending || committed)
    {
        return false;
    }
    packSession(pkt);
    return true;
}

void ICACHE_RAM_ATTR SessionLink_MaybeApply(uint8_t nonce)
{
    if (!pending || (int8_t)(nonce - applyNonce) < 0)
    {
        return;
    }
    pending = false;
    if (!committed)
    {
        if (initiator && txRetries < SESSIONLINK_MAX_RETRIES)
        {
            txRetries++;
            armRequested = true;
        }
        return;
    }
    txRetries = 0;
    active = true;
    const uint32_t seed = SessionLink_MixSeed(OtaGetUidSeed(), pendingNonce);
    reseed(seed, SessionLink_CrcXor(seed));
#if defined(ZARNITSA_AIR_CRYPTO)
    // The anchor is the nonce grid point where the switch actually fired
    // (identical on both sides), not necessarily applyNonce itself. The
    // initiator applies one slot early, so its apply-tick packet gets a
    // reserved IV instead of the IV 0 the peer will use a slot later
    if (initiator ? confirmedCrypto : pendingCrypto)
    {
        AirCrypto_SessionStart(pendingNonce, nonce, initiator);
        DBGLN("SessionLink: payload encryption active");
    }
#endif
    DBGLN("SessionLink: session layer active");
}

bool ICACHE_RAM_ATTR SessionLink_IsActive()
{
    return active;
}

#endif // ZARNITSA_SESSION_LINK
