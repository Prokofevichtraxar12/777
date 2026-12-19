#include "AirCrypto.h"

#if defined(ZARNITSA_AIR_CRYPTO)

#include <string.h>

// Defined in common.cpp (firmware) / test stub (native); declared here
// because include/common.h drags in the radio driver headers, which are not
// on this library's include path in the native test build
extern bool InBindingMode;

// ---------------------------------------------------------------------------
// AES-128, encryption direction only (CTR needs nothing else). The tables
// are deliberately NOT const so they land in DRAM: every entry point runs in
// ISR context, where flash rodata may be unreachable on ESP8285.
// ---------------------------------------------------------------------------

static uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint8_t rcon[10] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36 };

static uint8_t roundKeys[176];
static uint8_t airKey[16];
static bool keyReady;

static uint32_t cryptoSlot;   // slots since the session apply, tracks OtaNonce deltas
static uint8_t lastNonce;     // OtaNonce anchor for delta tracking
static uint8_t ivEpoch;       // bumps on backwards deltas: (key, IV) never recurs
static bool firstAltIv;       // initiator: mark the apply-tick packet with a reserved IV
static bool active;

void ICACHE_RAM_ATTR AirCrypto_KeySchedule(const uint8_t key[16], uint8_t scheduleOut[176])
{
    memcpy(scheduleOut, key, 16);
    uint8_t temp[4] = { key[12], key[13], key[14], key[15] };
    for (int i = 16; i < 176; i += 4)
    {
        if ((i & 15) == 0)
        {
            const uint8_t t = temp[0];
            temp[0] = sbox[temp[1]] ^ rcon[(i >> 4) - 1];
            temp[1] = sbox[temp[2]];
            temp[2] = sbox[temp[3]];
            temp[3] = sbox[t];
        }
        for (int j = 0; j < 4; j++)
        {
            temp[j] ^= scheduleOut[i - 16 + j];
            scheduleOut[i + j] = temp[j];
        }
    }
}

static uint8_t ICACHE_RAM_ATTR xtime(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}

void ICACHE_RAM_ATTR AirCrypto_Aes128EncryptBlock(const uint8_t keySchedule[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t state[16];
    memcpy(state, in, 16);

    // Round 0
    for (int i = 0; i < 16; i++)
        state[i] ^= keySchedule[i];

    for (int round = 1; round <= 10; round++)
    {
        // SubBytes
        for (int i = 0; i < 16; i++)
            state[i] = sbox[state[i]];
        // ShiftRows (state is column-major: byte r + 4*c)
        uint8_t t;
        t = state[1]; state[1] = state[5]; state[5] = state[9]; state[9] = state[13]; state[13] = t;
        t = state[2]; state[2] = state[10]; state[10] = t; t = state[6]; state[6] = state[14]; state[14] = t;
        t = state[15]; state[15] = state[11]; state[11] = state[7]; state[7] = state[3]; state[3] = t;
        // MixColumns (skipped in the final round)
        if (round < 10)
        {
            for (int c = 0; c < 4; c++)
            {
                uint8_t *col = &state[4 * c];
                const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                const uint8_t x = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= x ^ xtime((uint8_t)(a0 ^ a1));
                col[1] ^= x ^ xtime((uint8_t)(a1 ^ a2));
                col[2] ^= x ^ xtime((uint8_t)(a2 ^ a3));
                col[3] ^= x ^ xtime((uint8_t)(a3 ^ a0));
            }
        }
        // AddRoundKey
        for (int i = 0; i < 16; i++)
            state[i] ^= keySchedule[16 * round + i];
    }
    memcpy(out, state, 16);
}

void ICACHE_RAM_ATTR AirCrypto_SetKey(const uint8_t key[16])
{
    AirCrypto_SessionStop();
    keyReady = false;
    memset(airKey, 0, sizeof(airKey));
    if (!key)
    {
        return;
    }
    for (int i = 0; i < 16; i++)
    {
        if (key[i] != 0)
        {
            keyReady = true;
            break;
        }
    }
    if (keyReady)
    {
        memcpy(airKey, key, sizeof(airKey));
    }
}

bool ICACHE_RAM_ATTR AirCrypto_HasKey()
{
    return keyReady;
}

void ICACHE_RAM_ATTR AirCrypto_DeriveKey(const uint8_t material[16], uint32_t sessionNonce, uint8_t keyOut[16])
{
    // "ZARNITSA-AIR" is exactly 12 bytes. The hop UID is not mixed in.
    uint8_t block[16] = {
        (uint8_t)sessionNonce, (uint8_t)(sessionNonce >> 8),
        (uint8_t)(sessionNonce >> 16), (uint8_t)(sessionNonce >> 24),
        'Z', 'A', 'R', 'N', 'I', 'T', 'S', 'A', '-', 'A', 'I', 'R'
    };

    uint8_t schedule[176];
    AirCrypto_KeySchedule(material, schedule);
    AirCrypto_Aes128EncryptBlock(schedule, block, keyOut);
    memset(schedule, 0, sizeof(schedule));
}

void ICACHE_RAM_ATTR AirCrypto_SessionStart(uint32_t sessionNonce, uint8_t atNonce, bool alternateFirstIv)
{
    if (!keyReady)
    {
        return;
    }
    uint8_t key[16];
    AirCrypto_DeriveKey(airKey, sessionNonce, key);
    AirCrypto_KeySchedule(key, roundKeys);
    memset(key, 0, sizeof(key));
    cryptoSlot = 0;
    lastNonce = atNonce;
    ivEpoch = 0;
    firstAltIv = alternateFirstIv;
    active = true;
}

void ICACHE_RAM_ATTR AirCrypto_SessionStop()
{
    active = false;
    cryptoSlot = 0;
    ivEpoch = 0;
    firstAltIv = false;
    memset(roundKeys, 0, sizeof(roundKeys));
}

void ICACHE_RAM_ATTR AirCrypto_NonceSync(uint8_t newNonce)
{
    if (!active)
    {
        return;
    }
    // A fresh nonce observation ends the apply tick: an unconsumed
    // alternate IV must not leak into a regular slot
    firstAltIv = false;
    // OtaNonce deltas are always small; a correction larger than +/-127 slots
    // means the link is lost and a fresh session follows anyway. A backwards
    // delta (rate change resets the nonce to 0) would revisit old cryptoSlot
    // values, so it bumps the IV epoch: CTR keystream is never reused.
    const int8_t delta = (int8_t)(newNonce - lastNonce);
    if (delta < 0)
    {
        ivEpoch++;
    }
    cryptoSlot += delta;
    lastNonce = newNonce;
}

bool ICACHE_RAM_ATTR AirCrypto_IsActive()
{
    return active;
}

uint16_t ICACHE_RAM_ATTR OtaCrcSlotValidator()
{
    if (!active)
    {
        return OtaNonce;
    }
    // Bind the whole counter so a counter/layer mismatch fails the CRC and
    // the packet is dropped instead of reaching the FC as garbage
    return (uint16_t)(cryptoSlot ^ (cryptoSlot >> 16));
}

void ICACHE_RAM_ATTR AirCrypto_CryptPacket(OTA_Packet_s *pkt)
{
    if (!active || InBindingMode || pkt->std.type == PACKET_TYPE_SYNC)
    {
        return;
    }
    uint8_t iv[16] = {
        (uint8_t)cryptoSlot, (uint8_t)(cryptoSlot >> 8),
        (uint8_t)(cryptoSlot >> 16), (uint8_t)(cryptoSlot >> 24),
        ivEpoch,
    };
    if (firstAltIv)
    {
        // One-off IV for the initiator's apply-tick packet (see the header);
        // 0xA5 never appears here in regular operation
        iv[5] = 0xA5;
        firstAltIv = false;
    }
    uint8_t stream[16];
    AirCrypto_Aes128EncryptBlock(roundKeys, iv, stream);

    // Byte 0 (type + crcHigh) and the CRC bytes stay in the clear
    uint8_t * const raw = (uint8_t *)pkt;
    const uint8_t len = OtaIsFullRes ? (OTA8_PACKET_SIZE - 3) : (OTA4_PACKET_SIZE - 2);
    for (uint8_t i = 0; i < len; i++)
    {
        raw[1 + i] ^= stream[i];
    }
}

#endif // ZARNITSA_AIR_CRYPTO
