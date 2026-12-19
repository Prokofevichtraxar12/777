#include <cstdint>
#include <cstring>
#include <unity.h>

#include <FHSS.h>
#include <OTA.h>
#include "common.h"
#include "options.h"
#include <SessionLink.h>
#include <AirCrypto.h>

// Globals normally provided by common.cpp (excluded from the native build)
connectionState_e connectionState = disconnected;
bool InBindingMode = false;
uint32_t sessionlink_test_entropy = 0xDEADBEEF;

static const uint8_t testUid[6] = { 0, 0, 0x11, 0x22, 0x33, 0x44 };
static const uint8_t testAir[16] = {
    0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
    0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef
};

static void radioApplyNoop(uint32_t, uint16_t) {}

void setUp(void)
{
    memcpy(UID, testUid, sizeof(testUid));
    AirCrypto_SetKey(testAir);
    connectionState = disconnected;
    InBindingMode = false;
    firmwareOptions.is_airport = false;
    OtaNonce = 0;
    OtaIsFullRes = false;
    SessionLink_SetRadioApplyCallback(&radioApplyNoop);
    SessionLink_OnLinkDown(); // also stops any leaked crypto session
    OtaUpdateCrcInitFromUid();
    OtaUpdateSerializers(smHybridOr16ch, OTA4_PACKET_SIZE);
}

void tearDown(void) {}

// FIPS-197 appendix B known-answer: AES-128 encrypt
void test_aes128_fips197(void)
{
    const uint8_t key[16] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                              0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f };
    const uint8_t plain[16] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
    const uint8_t expect[16] = { 0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                                 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a };
    uint8_t schedule[176];
    AirCrypto_KeySchedule(key, schedule);
    uint8_t out[16];
    AirCrypto_Aes128EncryptBlock(schedule, plain, out);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, out, 16);
}

// AES-ECB(testAir, nonce || "ZARNITSA-AIR"). The hop UID is not an input.
void test_derive_key_vector(void)
{
    const uint8_t expect[16] = { 0x64, 0x4d, 0x4c, 0xbe, 0x1d, 0x89, 0x2e, 0xad,
                                 0x12, 0xf1, 0xf0, 0xf5, 0x99, 0xe8, 0x9d, 0x53 };
    uint8_t key[16];
    AirCrypto_DeriveKey(testAir, 0x12345678, key);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, key, 16);

    uint8_t other[16];
    AirCrypto_DeriveKey(testAir, 0x12345679, other);
    TEST_ASSERT_NOT_EQUAL(0, memcmp(key, other, 16));

    uint8_t changed[16];
    memcpy(changed, testAir, sizeof(changed));
    changed[0] ^= 0x01;
    AirCrypto_DeriveKey(changed, 0x12345678, other);
    TEST_ASSERT_NOT_EQUAL(0, memcmp(key, other, 16));

    UID[2] ^= 0xff;
    AirCrypto_DeriveKey(testAir, 0x12345678, other);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(key, other, 16);
    UID[2] ^= 0xff;
}

void test_empty_air_key_does_not_start(void)
{
    const uint8_t empty[16] = {};
    AirCrypto_SetKey(empty);
    AirCrypto_SessionStart(0x12345678, 10, false);
    TEST_ASSERT_FALSE(AirCrypto_IsActive());
    TEST_ASSERT_FALSE(AirCrypto_HasKey());
}

void test_session_start_activates_and_stop_clears(void)
{
    TEST_ASSERT_FALSE(AirCrypto_IsActive());
    AirCrypto_SessionStart(0x12345678, 10, false);
    TEST_ASSERT_TRUE(AirCrypto_IsActive());
    AirCrypto_SessionStop();
    TEST_ASSERT_FALSE(AirCrypto_IsActive());
}

// The CTR keystream must match the independently computed block for slot 42
void test_crypt_packet_uses_slot_counter(void)
{
    const uint8_t expectStream[16] = { 0x23, 0xa5, 0x6a, 0x9f, 0xf0, 0xce, 0xcd, 0x96,
                                       0x15, 0xe6, 0xd4, 0x7b, 0x3c, 0x96, 0x44, 0x36 };
    AirCrypto_SessionStart(0x12345678, 0, false);
    for (uint8_t n = 1; n <= 42; n++)
        AirCrypto_NonceSync(n); // cryptoSlot = 42

    OTA_Packet_s pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&pkt);

    // Byte 0 and the CRC byte stay clear; bytes 1..6 carry the keystream
    const uint8_t *raw = (const uint8_t *)&pkt;
    TEST_ASSERT_EQUAL_UINT8(PACKET_TYPE_RCDATA, raw[0]);
    TEST_ASSERT_EQUAL_UINT8(0, raw[7]);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expectStream, raw + 1, 6);

    // CTR is symmetric: a second pass restores the zeros
    AirCrypto_CryptPacket(&pkt);
    TEST_ASSERT_EQUAL_UINT8(PACKET_TYPE_RCDATA, raw[0]);
    for (int i = 1; i < 8; i++)
        TEST_ASSERT_EQUAL_UINT8(0, raw[i]);
}

void test_crypt_packet_full_res_length(void)
{
    OtaIsFullRes = true;
    OtaUpdateSerializers(smWideOr8ch, OTA8_PACKET_SIZE);
    AirCrypto_SessionStart(0x12345678, 0, false);

    OTA_Packet_s pkt;
    memset(&pkt, 0x5A, sizeof(pkt));
    pkt.full.sync.packetType = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&pkt);

    const uint8_t *raw = (const uint8_t *)&pkt;
    TEST_ASSERT_EQUAL_UINT8(PACKET_TYPE_RCDATA, raw[0]); // type bits clear
    // 10 payload bytes encrypted, CRC bytes untouched
    TEST_ASSERT_EQUAL_UINT8(0x5A, raw[11]);
    TEST_ASSERT_EQUAL_UINT8(0x5A, raw[12]);
    bool changed = false;
    for (int i = 1; i <= 10; i++)
        changed |= (raw[i] != 0x5A);
    TEST_ASSERT_TRUE(changed);
}

void test_sync_packet_never_encrypted(void)
{
    AirCrypto_SessionStart(0x12345678, 0, false);
    OTA_Packet_s pkt;
    memset(&pkt, 0xA5, sizeof(pkt));
    pkt.std.type = PACKET_TYPE_SYNC;
    AirCrypto_CryptPacket(&pkt);
    const uint8_t *raw = (const uint8_t *)&pkt;
    for (int i = 0; i < 8; i++)
        TEST_ASSERT_EQUAL_UINT8(i == 0 ? (0xA4 | PACKET_TYPE_SYNC) : 0xA5, raw[i]);
}

void test_inactive_crypto_is_transparent(void)
{
    OTA_Packet_s pkt;
    memset(&pkt, 0x5A, sizeof(pkt));
    pkt.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&pkt); // no session: must not touch the packet
    const uint8_t *raw = (const uint8_t *)&pkt;
    for (int i = 0; i < 8; i++)
        TEST_ASSERT_EQUAL_UINT8(i == 0 ? (0x58 | PACKET_TYPE_RCDATA) : 0x5A, raw[i]);
    TEST_ASSERT_EQUAL_UINT16(OtaNonce, OtaCrcSlotValidator());
}

void test_nonce_sync_wraps_and_corrects(void)
{
    AirCrypto_SessionStart(0x12345678, 250, false);
    // Walk 10 slots forward across the wrap
    for (uint16_t n = 251; n < 261; n++)
        AirCrypto_NonceSync((uint8_t)n);
    const uint16_t v10 = OtaCrcSlotValidator(); // cryptoSlot = 10
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(10 ^ 0), v10);

    // RX sync-packet correction: nonce jumps backwards by 3 (4 -> 1)
    AirCrypto_NonceSync(1);
    TEST_ASSERT_EQUAL_UINT16(7, OtaCrcSlotValidator());
}

void test_validator_binds_counter_high_bytes(void)
{
    AirCrypto_SessionStart(0x12345678, 0, false);
    // Two full nonce wraps: cryptoSlot = 512, high bytes enter the validator
    for (uint32_t n = 1; n <= 512; n++)
        AirCrypto_NonceSync((uint8_t)n);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(512 ^ (512 >> 16)), OtaCrcSlotValidator());
    TEST_ASSERT_NOT_EQUAL(OtaNonce, OtaCrcSlotValidator());
}

// Same call sequence on both "sides" must produce the same keystream: this
// is what keeps a TX/RX pair in lockstep without any counter on the air
void test_two_sides_stay_aligned(void)
{
    OTA_Packet_s a, b;
    memset(&a, 0x11, sizeof(a));
    a.std.type = PACKET_TYPE_RCDATA;

    AirCrypto_SessionStart(0xCAFEBABE, 100, false);
    for (uint16_t n = 101; n <= 200; n++)
        AirCrypto_NonceSync((uint8_t)n);
    AirCrypto_CryptPacket(&a);
    const uint16_t validatorA = OtaCrcSlotValidator();
    AirCrypto_SessionStop();

    memset(&b, 0x11, sizeof(b));
    b.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_SessionStart(0xCAFEBABE, 100, false);
    for (uint16_t n = 101; n <= 200; n++)
        AirCrypto_NonceSync((uint8_t)n);
    AirCrypto_CryptPacket(&b);

    TEST_ASSERT_EQUAL_UINT16(validatorA, OtaCrcSlotValidator());
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)&a, (const uint8_t *)&b, 8);
}

// Negotiation through SessionLink: the crypto flag must reach both apply
// paths only when the peer echoed it
void test_sessionlink_negotiates_crypto(void)
{
    connectionState = connected;
    OtaNonce = 10;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();

    OTA_AutoTune_s pkt;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    TEST_ASSERT_EQUAL(1, pkt.base); // the TX offers encryption

    // The RX takes the offer and echoes it back
    SessionLink_RxReceive(&pkt);
    OTA_AutoTune_s echo;
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&echo));
    TEST_ASSERT_EQUAL(1, echo.base);

    // The TX confirms and applies: encryption starts on both apply paths
    SessionLink_TxReceive(&echo);
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    SessionLink_TxPacketSent();
    SessionLink_MaybeApply(pkt.applyNonce);
    TEST_ASSERT_TRUE(AirCrypto_IsActive());
}

void test_sessionlink_plaintext_offer_gets_plaintext_session(void)
{
    connectionState = connected;
    OtaNonce = 10;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();

    OTA_AutoTune_s pkt;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    pkt.base = 0; // an older RX ignores the bit and echoes 0
    SessionLink_TxReceive(&pkt);
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    TEST_ASSERT_EQUAL(0, pkt.base);
    SessionLink_TxPacketSent();
    SessionLink_MaybeApply(pkt.applyNonce);
    TEST_ASSERT_TRUE(SessionLink_IsActive());
    TEST_ASSERT_FALSE(AirCrypto_IsActive());
}

void test_sessionlink_link_down_stops_crypto(void)
{
    connectionState = connected;
    OtaNonce = 10;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();

    OTA_AutoTune_s pkt;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    SessionLink_RxReceive(&pkt);
    OTA_AutoTune_s echo;
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&echo));
    SessionLink_TxReceive(&echo);
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    SessionLink_TxPacketSent();
    SessionLink_MaybeApply(pkt.applyNonce);
    TEST_ASSERT_TRUE(AirCrypto_IsActive());

    SessionLink_OnLinkDown();
    TEST_ASSERT_FALSE(AirCrypto_IsActive());
    TEST_ASSERT_EQUAL_UINT16(OtaNonce, OtaCrcSlotValidator());
}

// A backwards nonce delta (rate change resets OtaNonce to 0) revisits old
// cryptoSlot values; the IV epoch must make the keystream differ anyway
void test_backward_delta_bumps_iv_epoch(void)
{
    OTA_Packet_s first, second;

    AirCrypto_SessionStart(0x12345678, 0, false);
    for (uint8_t n = 1; n <= 10; n++)
        AirCrypto_NonceSync(n); // cryptoSlot = 10
    memset(&first, 0, sizeof(first));
    first.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&first);

    // Rate change: nonce resets 10 -> 0 (delta -10, epoch++), walk back to 10
    AirCrypto_NonceSync(0);
    for (uint8_t n = 1; n <= 10; n++)
        AirCrypto_NonceSync(n); // cryptoSlot = 10 again, epoch = 1
    TEST_ASSERT_EQUAL_UINT16(10, OtaCrcSlotValidator());
    memset(&second, 0, sizeof(second));
    second.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&second);

    // Same slot counter, same plaintext: ciphertext must differ (no reuse)
    TEST_ASSERT_NOT_EQUAL(0, memcmp(&first, &second, 8));
}

// The initiator applies one slot before its OtaNonce reaches the anchor, so
// its apply-tick packet must not consume IV 0 (the peer uses IV 0 a slot
// later); it gets a reserved IV, and only for that one packet
void test_initiator_first_packet_uses_alternate_iv(void)
{
    OTA_Packet_s reference, first, second;

    AirCrypto_SessionStart(0x12345678, 0, false);
    memset(&reference, 0, sizeof(reference));
    reference.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&reference); // normal IV 0 keystream

    AirCrypto_SessionStart(0x12345678, 0, true);
    memset(&first, 0, sizeof(first));
    first.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&first); // reserved IV: must differ from IV 0
    TEST_ASSERT_NOT_EQUAL(0, memcmp(&reference, &first, 8));

    memset(&second, 0, sizeof(second));
    second.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&second); // alternate IV consumed: back to IV 0
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)&reference, (const uint8_t *)&second, 8);
}

// An unconsumed alternate IV dies at the next nonce observation, so it can
// never leak into a regular slot when the apply tick sends nothing
void test_alternate_iv_expires_on_nonce_sync(void)
{
    OTA_Packet_s reference, pkt;

    AirCrypto_SessionStart(0x12345678, 0, false);
    memset(&reference, 0, sizeof(reference));
    reference.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&reference); // normal IV 0

    AirCrypto_SessionStart(0x12345678, 0, true);
    AirCrypto_NonceSync(0); // the apply tick passed with no transmit (delta 0)
    memset(&pkt, 0, sizeof(pkt));
    pkt.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&pkt);
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)&reference, (const uint8_t *)&pkt, 8);
}

void test_binding_mode_is_transparent(void)
{
    AirCrypto_SessionStart(0x12345678, 0, false);
    InBindingMode = true;
    OTA_Packet_s pkt;
    memset(&pkt, 0x5A, sizeof(pkt));
    pkt.std.type = PACKET_TYPE_RCDATA;
    AirCrypto_CryptPacket(&pkt);
    const uint8_t *raw = (const uint8_t *)&pkt;
    for (int i = 0; i < 8; i++)
        TEST_ASSERT_EQUAL_UINT8(i == 0 ? (0x58 | PACKET_TYPE_RCDATA) : 0x5A, raw[i]);
}

// Gemini telemetry spans two different payloads over one slot IV; a unit in
// gemini mode declares itself incapable and gets a plaintext session instead
void test_sessionlink_crypto_capability_gate(void)
{
    SessionLink_SetCryptoCapable(false);
    connectionState = connected;
    OtaNonce = 10;
    SessionLink_TxArmRequest();
    SessionLink_TxUpdate();

    OTA_AutoTune_s pkt;
    TEST_ASSERT_TRUE(SessionLink_TxGetPacket(&pkt));
    TEST_ASSERT_EQUAL(1, pkt.base); // the TX still offers

    // The RX is a second device: wipe the TX-side statics this process shares
    SessionLink_OnLinkDown();
    connectionState = connected;
    OtaNonce = 10;

    SessionLink_RxReceive(&pkt);
    OTA_AutoTune_s echo;
    TEST_ASSERT_TRUE(SessionLink_RxGetTelemetry(&echo));
    TEST_ASSERT_EQUAL(0, echo.base); // but this RX cannot take it
    echo.kind = SESSIONLINK_COMMIT_KIND;
    SessionLink_RxReceive(&echo);
    SessionLink_MaybeApply(pkt.applyNonce);
    TEST_ASSERT_TRUE(SessionLink_IsActive());
    TEST_ASSERT_FALSE(AirCrypto_IsActive());
    SessionLink_SetCryptoCapable(true);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    UNITY_BEGIN();
    RUN_TEST(test_aes128_fips197);
    RUN_TEST(test_derive_key_vector);
    RUN_TEST(test_empty_air_key_does_not_start);
    RUN_TEST(test_session_start_activates_and_stop_clears);
    RUN_TEST(test_crypt_packet_uses_slot_counter);
    RUN_TEST(test_crypt_packet_full_res_length);
    RUN_TEST(test_sync_packet_never_encrypted);
    RUN_TEST(test_inactive_crypto_is_transparent);
    RUN_TEST(test_nonce_sync_wraps_and_corrects);
    RUN_TEST(test_validator_binds_counter_high_bytes);
    RUN_TEST(test_two_sides_stay_aligned);
    RUN_TEST(test_sessionlink_negotiates_crypto);
    RUN_TEST(test_sessionlink_plaintext_offer_gets_plaintext_session);
    RUN_TEST(test_sessionlink_link_down_stops_crypto);
    RUN_TEST(test_backward_delta_bumps_iv_epoch);
    RUN_TEST(test_initiator_first_packet_uses_alternate_iv);
    RUN_TEST(test_alternate_iv_expires_on_nonce_sync);
    RUN_TEST(test_binding_mode_is_transparent);
    RUN_TEST(test_sessionlink_crypto_capability_gate);
    return UNITY_END();
}
