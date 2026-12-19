#include <cstdint>
#include <cstring>
#include <unity.h>

#include <FHSS.h>
#include <OTA.h>
#include "common.h"
#include "options.h"
#include <SessionLink.h>

// Globals normally provided by common.cpp (excluded from the native build)
connectionState_e connectionState = disconnected;
bool InBindingMode = false;
uint32_t sessionlink_test_entropy = 0xDEADBEEF;

static uint8_t rendezvous[FHSS_SEQUENCE_LEN];
static uint16_t rendezvousCrc;

// Radio-apply callback mock
static int cbCalls;
static uint32_t cbSeed;
static uint16_t cbCrc;
static void radioApplyMock(uint32_t seed, uint16_t crcInit)
{
    cbCalls++;
    cbSeed = seed;
    cbCrc = crcInit;
}

static void saveRendezvous()
{
    memcpy(rendezvous, FHSSsequence, FHSS_SEQUENCE_LEN);
    rendezvousCrc = OtaCrcInitializer;
}

static bool onRendezvousLayer()
{
    return memcmp(rendezvous, FHSSsequence, FHSS_SEQUENCE_LEN) == 0 &&
           OtaCrcInitializer == rendezvousCrc;
}

static void fillSessionPacket(OTA_AutoTune_s *pkt, uint32_t nonce, uint8_t applyNonce)
{
    pkt->version = OTA_VERSION_ID;
    pkt->kind = SESSIONLINK_PKT_KIND;
    pkt->base = 0;
    pkt->applyNonce = applyNonce;
    pkt->mask[0] = (uint8_t)nonce;
    pkt->mask[1] = (uint8_t)(nonce >> 8);
    pkt->mask[2] = (uint8_t)(nonce >> 16);
    pkt->blocked = (uint8_t)(nonce >> 24);
}

static void receiveAndCommit(OTA_AutoTune_s pkt)
{
    SessionLink_RxReceive(&pkt);
    pkt.kind = SESSIONLINK_COMMIT_KIND;
    SessionLink_RxReceive(&pkt);
}

void setUp(void)
{
    UID[0] = 0; UID[1] = 0;
    UID[2] = 0x11; UID[3] = 0x22; UID[4] = 0x33; UID[5] = 0x44;
    connectionState = disconnected;
    InBindingMode = false;
    firmwareOptions.is_airport = false;
    OtaNonce = 0;
    SessionLink_SetRadioApplyCallback(&radioApplyMock);
    SessionLink_OnLinkDown(); // clear any state leaked from a previous test
    cbCalls = 0;
    OtaUpdateCrcInitFromUid();
    FHSSrandomiseFHSSsequence(OtaGetUidSeed());
    FHSSsetCurrIndex(0);
    saveRendezvous();
}

void tearDown(void) {}

void test_mix_seed_deterministic(void)
{
    const uint32_t uidSeed = 0x11223344;
    TEST_ASSERT_EQUAL_UINT32(SessionLink_MixSeed(uidSeed, 0x12345678),
                             SessionLink_MixSeed(uidSeed, 0x12345678));
    TEST_ASSERT_NOT_EQUAL(SessionLink_MixSeed(uidSeed, 0x12345678),
                          SessionLink_MixSeed(uidSeed, 0x12345679));
    TEST_ASSERT_NOT_EQUAL(SessionLink_MixSeed(uidSeed, 0x12345678),
                          SessionLink_MixSeed(uidSeed ^ 1, 0x12345678));
    // Nearby nonces must avalanche to unrelated seeds
    TEST_ASSERT_NOT_EQUAL(SessionLink_MixSeed(uidSeed, 1), SessionLink_MixSeed(uidSeed, 2));
}

void test_tx_arm_builds_session_packet(void)
{
    connectionState = connected;
    OtaNonce = 10;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();

    OTA_AutoTune_s pkt;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    TEST_ASSERT_EQUAL(SESSIONLINK_PKT_KIND, pkt.kind);
    TEST_ASSERT_EQUAL(OTA_VERSION_ID, pkt.version);
    TEST_ASSERT_EQUAL_UINT8(10 + 24, pkt.applyNonce);
    TEST_ASSERT_EQUAL_UINT32(0xDEADBEEF,
        (uint32_t)pkt.mask[0] | ((uint32_t)pkt.mask[1] << 8) |
        ((uint32_t)pkt.mask[2] << 16) | ((uint32_t)pkt.blocked << 24));

    // The burst continues until the echo comes back
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));

    // Echo from the RX turns the burst into repeated commits
    SessionLink_TxReceive(&pkt);
    for (int i = 0; i < 3; ++i)
    {
        TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
        TEST_ASSERT_EQUAL(SESSIONLINK_COMMIT_KIND, pkt.kind);
        SessionLink_TxPacketSent();
    }
    TEST_ASSERT_FALSE(SessionLink_TxGetPacket(&pkt));

    // Confirmed handshake: the TX applies at applyNonce
    SessionLink_MaybeApply(10 + 24);
    TEST_ASSERT_TRUE(SessionLink_IsActive());
}

void test_tx_unconfirmed_handshake_retries_then_gives_up(void)
{
    connectionState = connected;
    OTA_AutoTune_s pkt;

    // SESSIONLINK_MAX_RETRIES retries after the first attempt, then the TX
    // leaves the link on the rendezvous layer (e.g. RX with older firmware)
    SessionLink_TxArmRequest();
    for (int attempt = 0; attempt <= 4; attempt++)
    {
        SessionLink_TxUpdate();
        TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
        SessionLink_MaybeApply(pkt.applyNonce);
        TEST_ASSERT_FALSE(SessionLink_IsActive());
        TEST_ASSERT_TRUE(onRendezvousLayer());
    }
    // Retries exhausted: no re-arm, no more session packets
    SessionLink_TxUpdate();
    TEST_ASSERT_FALSE(SessionLink_TxGetPacket(&pkt));
}

void test_tx_ignores_foreign_echo(void)
{
    connectionState = connected;
    OtaNonce = 10;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();

    OTA_AutoTune_s pkt;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));

    OTA_AutoTune_s foreign;
    fillSessionPacket(&foreign, 0x0BADF00D, pkt.applyNonce);
    SessionLink_TxReceive(&foreign);
    // Wrong nonce: not confirmed, burst continues
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
}

void test_tx_not_armed_when_disconnected_or_binding(void)
{
    OTA_AutoTune_s pkt;

    connectionState = disconnected;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();
    TEST_ASSERT_FALSE(SessionLink_TxGetPacket(&pkt));

    connectionState = connected;
    InBindingMode = true;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();
    TEST_ASSERT_FALSE(SessionLink_TxGetPacket(&pkt));

    // Airport never carries session packets, so arming must not happen there
    InBindingMode = false;
    firmwareOptions.is_airport = true;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();
    TEST_ASSERT_FALSE(SessionLink_TxGetPacket(&pkt));
}

void test_rx_echoes_received_packet(void)
{
    OtaNonce = 10;
    OTA_AutoTune_s pkt;
    fillSessionPacket(&pkt, 0x12345678, OtaNonce + 24);
    SessionLink_RxReceive(&pkt);

    OTA_AutoTune_s echo;
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&echo));
    TEST_ASSERT_EQUAL(SESSIONLINK_PKT_KIND, echo.kind);
    TEST_ASSERT_EQUAL_UINT8(OtaNonce + 24, echo.applyNonce);
    TEST_ASSERT_EQUAL_UINT32(0x12345678,
        (uint32_t)echo.mask[0] | ((uint32_t)echo.mask[1] << 8) |
        ((uint32_t)echo.mask[2] << 16) | ((uint32_t)echo.blocked << 24));

    // The echo repeats for the whole pending window and stops after apply
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&echo));
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&echo));
    SessionLink_MaybeApply(OtaNonce + 24);
    TEST_ASSERT_FALSE(SessionLink_RxGetTelemetry(&echo));
}

void test_missing_echo_or_foreign_commit_keeps_rx_on_rendezvous(void)
{
    OTA_AutoTune_s pkt;
    OtaNonce = 248;
    fillSessionPacket(&pkt, 0x12345678, 14);
    SessionLink_RxReceive(&pkt);
    OtaNonce = 0;
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&pkt));
    pkt.kind = SESSIONLINK_COMMIT_KIND;
    pkt.mask[0] ^= 1;
    SessionLink_RxReceive(&pkt);
    SessionLink_MaybeApply(14);
    TEST_ASSERT_FALSE(SessionLink_IsActive());
    TEST_ASSERT_TRUE(onRendezvousLayer());
}

void test_lbt_suppressed_commit_does_not_switch_tx(void)
{
    OTA_AutoTune_s pkt;
    connectionState = connected;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    SessionLink_TxPacketSent();
    SessionLink_TxReceive(&pkt);
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    TEST_ASSERT_EQUAL(SESSIONLINK_COMMIT_KIND, pkt.kind);
    SessionLink_MaybeApply(pkt.applyNonce);
    TEST_ASSERT_FALSE(SessionLink_IsActive());
}

void test_sparse_echo_commit_and_reconnect(void)
{
    // Run the two endpoints in turn with the real serialised messages. At
    // 1:16 the first downlink is the only echo before the 24-slot switch.
    connectionState = connected;
    OtaNonce = 240;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();
    OTA_AutoTune_s offer, echo, commit;
    OtaNonce = 243;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&offer));
    SessionLink_TxPacketSent();
    TEST_ASSERT_EQUAL(8, offer.applyNonce);
    SessionLink_OnLinkDown();
    SessionLink_RxReceive(&offer);
    OtaNonce = 0;
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&echo));
    SessionLink_MaybeApply(8); // throw away this echo
    TEST_ASSERT_FALSE(SessionLink_IsActive());

    SessionLink_OnLinkDown();
    OtaNonce = 240;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate(); // fixed test entropy, same offer
    OtaNonce = 0;
    SessionLink_TxReceive(&echo);
    OtaNonce = 3;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&commit));
    TEST_ASSERT_EQUAL(SESSIONLINK_COMMIT_KIND, commit.kind);
    SessionLink_TxPacketSent();
    SessionLink_MaybeApply(8);
    TEST_ASSERT_TRUE(SessionLink_IsActive());
    const uint32_t seed = cbSeed;
    const uint16_t crc = cbCrc;
    SessionLink_TxArmRequest(); // downlink resumes before the RX timeout
    SessionLink_TxUpdate();
    TEST_ASSERT_FALSE(SessionLink_TxGetPacket(&commit));
    TEST_ASSERT_TRUE(SessionLink_IsActive());

    SessionLink_OnLinkDown();
    OtaNonce = 243;
    SessionLink_RxReceive(&offer);
    OtaNonce = 3;
    SessionLink_RxReceive(&commit);
    TEST_ASSERT_FALSE(SessionLink_RxGetTelemetry(&echo));
    SessionLink_MaybeApply(8);
    TEST_ASSERT_TRUE(SessionLink_IsActive());
    TEST_ASSERT_EQUAL_UINT32(seed, cbSeed);
    TEST_ASSERT_EQUAL_UINT16(crc, cbCrc);
}

void test_rx_rejects_past_apply_nonce(void)
{
    OtaNonce = 10;
    OTA_AutoTune_s pkt;
    // A replayed packet whose switch moment is not in the future is ignored
    fillSessionPacket(&pkt, 0x12345678, OtaNonce);
    SessionLink_RxReceive(&pkt);
    fillSessionPacket(&pkt, 0x12345678, OtaNonce - 5);
    SessionLink_RxReceive(&pkt);

    OTA_AutoTune_s echo;
    TEST_ASSERT_FALSE(SessionLink_RxGetTelemetry(&echo));
    SessionLink_MaybeApply(OtaNonce);
    TEST_ASSERT_FALSE(SessionLink_IsActive());
}

void test_rx_rejects_wrong_version(void)
{
    OTA_AutoTune_s pkt;
    fillSessionPacket(&pkt, 0x12345678, 50);
    pkt.version = (OTA_VERSION_ID + 1) & 0xF;
    SessionLink_RxReceive(&pkt);

    OTA_AutoTune_s echo;
    TEST_ASSERT_FALSE(SessionLink_RxGetTelemetry(&echo));
}

void test_session_apply_switches_layer(void)
{
    const uint32_t sessionNonce = 0x12345678;
    const uint32_t uidSeed = OtaGetUidSeed();
    const uint32_t sessionSeed = SessionLink_MixSeed(uidSeed, sessionNonce);

    OTA_AutoTune_s pkt;
    OtaNonce = 10;
    fillSessionPacket(&pkt, sessionNonce, OtaNonce + 2);
    receiveAndCommit(pkt);

    SessionLink_MaybeApply(OtaNonce);
    TEST_ASSERT_FALSE(SessionLink_IsActive());
    TEST_ASSERT_TRUE(onRendezvousLayer());

    SessionLink_MaybeApply(OtaNonce + 1);
    TEST_ASSERT_FALSE(SessionLink_IsActive());

    SessionLink_MaybeApply(OtaNonce + 2);
    TEST_ASSERT_TRUE(SessionLink_IsActive());

    // FHSS sequence now matches the session seed, not the UID seed
    TEST_ASSERT_FALSE(onRendezvousLayer());
    uint8_t sessionSeq[FHSS_SEQUENCE_LEN];
    memcpy(sessionSeq, FHSSsequence, FHSS_SEQUENCE_LEN);
    FHSSrandomiseFHSSsequence(sessionSeed);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(sessionSeq, FHSSsequence, FHSS_SEQUENCE_LEN);

    // CRC initializer follows the session seed
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(rendezvousCrc ^ SessionLink_CrcXor(sessionSeed)),
                             OtaCrcInitializer);

    // The radio was told to follow the session layer
    TEST_ASSERT_EQUAL(1, cbCalls);
    TEST_ASSERT_EQUAL_UINT32(sessionSeed, cbSeed);
    TEST_ASSERT_EQUAL_UINT16(OtaCrcInitializer, cbCrc);
}

void test_link_down_restores_rendezvous(void)
{
    OTA_AutoTune_s pkt;
    OtaNonce = 10;
    fillSessionPacket(&pkt, 0x12345678, OtaNonce + 2);
    receiveAndCommit(pkt);
    SessionLink_MaybeApply(OtaNonce + 2);
    TEST_ASSERT_TRUE(SessionLink_IsActive());

    SessionLink_OnLinkDown();
    TEST_ASSERT_FALSE(SessionLink_IsActive());
    TEST_ASSERT_TRUE(onRendezvousLayer());

    // The radio was told to fall back to the UID rendezvous layer
    // (call 1 = session apply, call 2 = link down)
    TEST_ASSERT_EQUAL(2, cbCalls);
    TEST_ASSERT_EQUAL_UINT32(OtaGetUidSeed(), cbSeed);
    TEST_ASSERT_EQUAL_UINT16(rendezvousCrc, cbCrc);
}

void test_link_down_without_session_does_not_reseed(void)
{
    SessionLink_OnLinkDown();
    TEST_ASSERT_TRUE(onRendezvousLayer());
    TEST_ASSERT_EQUAL(0, cbCalls);
}

void test_maybe_apply_nonce_wraparound(void)
{
    OtaNonce = 250;
    OTA_AutoTune_s pkt;
    fillSessionPacket(&pkt, 0x12345678, 5); // armed at nonce 250, applies at 5
    receiveAndCommit(pkt);

    SessionLink_MaybeApply(250);
    TEST_ASSERT_FALSE(SessionLink_IsActive());
    SessionLink_MaybeApply(4);
    TEST_ASSERT_FALSE(SessionLink_IsActive());
    SessionLink_MaybeApply(5);
    TEST_ASSERT_TRUE(SessionLink_IsActive());
}

void test_radio_reapply_only_when_active(void)
{
    // No session: Radio.Config already set UID params, nothing to redo
    SessionLink_RadioReapply();
    TEST_ASSERT_EQUAL(0, cbCalls);

    // Session applied: a rate change re-Config would restore UID params,
    // RadioReapply puts the session values back
    OTA_AutoTune_s pkt;
    OtaNonce = 10;
    fillSessionPacket(&pkt, 0x12345678, OtaNonce + 1);
    receiveAndCommit(pkt);
    SessionLink_MaybeApply(OtaNonce + 1);
    TEST_ASSERT_TRUE(SessionLink_IsActive());

    cbCalls = 0;
    SessionLink_RadioReapply();
    const uint32_t sessionSeed = SessionLink_MixSeed(OtaGetUidSeed(), 0x12345678);
    TEST_ASSERT_EQUAL(1, cbCalls);
    TEST_ASSERT_EQUAL_UINT32(sessionSeed, cbSeed);
    TEST_ASSERT_EQUAL_UINT16(OtaCrcInitializer, cbCrc);
}

void test_apply_preserves_hop_index(void)
{
    OTA_AutoTune_s pkt;
    OtaNonce = 10;
    FHSSsetCurrIndex(42);
    fillSessionPacket(&pkt, 0x12345678, OtaNonce + 1);
    receiveAndCommit(pkt);
    SessionLink_MaybeApply(OtaNonce + 1);
    TEST_ASSERT_TRUE(SessionLink_IsActive());
    TEST_ASSERT_EQUAL_UINT8(42, FHSSgetCurrIndex());
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    UNITY_BEGIN();
    RUN_TEST(test_mix_seed_deterministic);
    RUN_TEST(test_tx_arm_builds_session_packet);
    RUN_TEST(test_tx_unconfirmed_handshake_retries_then_gives_up);
    RUN_TEST(test_tx_ignores_foreign_echo);
    RUN_TEST(test_tx_not_armed_when_disconnected_or_binding);
    RUN_TEST(test_rx_echoes_received_packet);
    RUN_TEST(test_missing_echo_or_foreign_commit_keeps_rx_on_rendezvous);
    RUN_TEST(test_lbt_suppressed_commit_does_not_switch_tx);
    RUN_TEST(test_sparse_echo_commit_and_reconnect);
    RUN_TEST(test_rx_rejects_past_apply_nonce);
    RUN_TEST(test_rx_rejects_wrong_version);
    RUN_TEST(test_session_apply_switches_layer);
    RUN_TEST(test_link_down_restores_rendezvous);
    RUN_TEST(test_link_down_without_session_does_not_reseed);
    RUN_TEST(test_maybe_apply_nonce_wraparound);
    RUN_TEST(test_radio_reapply_only_when_active);
    RUN_TEST(test_apply_preserves_hop_index);
    return UNITY_END();
}
