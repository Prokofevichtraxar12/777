#ifndef H_OTA
#define H_OTA

#include <cstddef>

#include "crc.h"
#include "crsf_protocol.h"
#include "telemetry_protocol.h"
#include "FIFO.h"

#define UID_LEN             6

#define OTA4_PACKET_SIZE     8U
#define OTA4_CRC_CALC_LEN    offsetof(OTA_Packet4_s, crcLow)
#define OTA8_PACKET_SIZE     13U
#define OTA8_CRC_CALC_LEN    offsetof(OTA_Packet8_s, crc)

// Packet header types
#define PACKET_TYPE_DATA        0b01
// Bidirectional extension. Unlike SYNC, the CRC must include the slot nonce.
#define PACKET_TYPE_AUTOTUNE    0b11
// Uplink only header types
#define PACKET_TYPE_RCDATA      0b00
#define PACKET_TYPE_SYNC        0b10
// Downlink only header types
#define PACKET_TYPE_LINKSTATS   0b00

// Mask used to XOR the ModelId into the SYNC packet for ModelMatch
#define MODELMATCH_MASK 0x3f

typedef struct {
    uint8_t fhssIndex;
    uint8_t nonce;
    uint8_t rfRateEnum;
    uint8_t switchEncMode:1,
            newTlmRatio:3,
            geminiMode:1,
            otaProtocol:2,
            ratePoll:1; // reserved (zero) outside Zarnitsa; never changes ARM
    uint8_t UID4;
    uint8_t UID5;
} PACKED OTA_Sync_s;

typedef struct {
    uint8_t uplink_RSSI_1:7,
            antenna:1;
    uint8_t uplink_RSSI_2:7,
            modelMatch:1;
    uint8_t lq:7,
            trueDiversityAvailable:1;
    int8_t SNR;
} PACKED OTA_LinkStats_s;

typedef struct {
    uint8_t raw[5]; // 4x 10-bit channels, see PackUInt11ToChannels4x10 for encoding
} PACKED OTA_Channels_4x10;

// RX proposals and active-map reports, TX confirmations. Fits both OTA sizes.
// mask bit i = sub-band i allowed (0 = jammed/blocked).
typedef struct {
    uint8_t version:4,      // mask version, incremented on every mask change
            kind:3,
            base:1;         // zero mask: base only; nonzero: base intersected with pool
    uint8_t applyNonce;     // OtaNonce value at which both sides install the new map
    uint8_t mask[3];        // 24 sub-bands, LSB = sub-band 0
    uint8_t blocked;
} PACKED OTA_AutoTune_s;

typedef struct {
    // The packet type must always be the low two bits of the first byte of the
    // packet to match the same placement in OTA_Packet8_s
    uint8_t type: 2,
            crcHigh: 6;
    union {
        /** PACKET_TYPE_RCDATA **/
        struct {
            OTA_Channels_4x10 ch;
            uint8_t switches:7, // includes stubbornAck
                    isArmed:1;
        } rc;
        /** PACKET_TYPE_RCDATA w/ DEBUG_RCVR_LINKSTATS **/
        struct {
            uint32_t packetNum; // LittleEndian
            uint8_t free[2];
        } PACKED dbg_linkstats;
        /** PACKET_TYPE_DATA uplink (to RX) **/
        struct {
            uint8_t packageIndex:7,
                    stubbornAck:1;
            uint8_t payload[ELRS4_DATA_UL_BYTES_PER_CALL];
        } data_ul;
        /** PACKET_TYPE_SYNC **/
        OTA_Sync_s sync;
        /** PACKET_TYPE_DATA / PACKET_TYPE_LINKSTATS downlink (to TX) **/
        struct {
            uint8_t packageIndex:7,
                    stubbornAck:1;
            union {
                struct {
                    OTA_LinkStats_s stats;
                    uint8_t payload[ELRS4_DATA_DL_BYTES_PER_CALL - sizeof(OTA_LinkStats_s)];
                } PACKED ul_link_stats;
                uint8_t payload[ELRS4_DATA_DL_BYTES_PER_CALL];
            };
        } data_dl;
        /** PACKET_TYPE_AUTOTUNE **/
        OTA_AutoTune_s autotune;
        /** PACKET_TYPE_DATA w/ firmwareOptions.is_airport **/
        struct {
            uint8_t free:2,
                    count:6;
            uint8_t payload[ELRS4_DATA_DL_BYTES_PER_CALL];
        } PACKED airport;
    };
    uint8_t crcLow;
} PACKED OTA_Packet4_s;

typedef struct {
    // Like OTA_Packet4_s **the type is always the low two bits of the first byte**,
    // but they are speficied in each type in the union as the other bits there
    // are not universal
    union {
        /** PACKET_TYPE_RCDATA **/
        struct {
            uint8_t packetType: 2,
                    stubbornAck: 1,
                    uplinkPower: 3,     // CRSF_power_level - 1 (1-8 is 0-7 in the air)
                    isHighAux: 1,       // true if chHigh are AUX6-9
                    isArmed: 1;         // Arm
            OTA_Channels_4x10 chLow;    // CH0-CH3
            OTA_Channels_4x10 chHigh;   // AUX2-5 or AUX6-9
        } PACKED rc;
        /** PACKET_TYPE_RCDATA w/ DEBUG_RCVR_LINKSTATS **/
        struct {
            uint8_t packetType; // actually struct rc's first byte
            uint32_t packetNum; // LittleEndian
            uint8_t free[6];
        } PACKED dbg_linkstats;
        /** PACKET_TYPE_DATA uplink (to RX) **/
        struct {
            uint8_t packetType: 2,
                    stubbornAck: 1,
                    packageIndex: 5;
            uint8_t payload[ELRS8_DATA_UL_BYTES_PER_CALL];
        } data_ul;
        /** PACKET_TYPE_SYNC **/
        struct {
            uint8_t packetType; // only low 2 bits
            OTA_Sync_s sync;
            uint8_t free[ELRS8_DATA_DL_BYTES_PER_CALL - sizeof(OTA_Sync_s)]; // 4
        } PACKED sync;
        /** PACKET_TYPE_DATA / PACKET_TYPE_LINKSTATS downlink (to TX) **/
        struct {
            uint8_t packetType: 2,
                    stubbornAck: 1,
                    packageIndex: 5;
            union {
                struct {
                    OTA_LinkStats_s stats;
                    uint8_t payload[ELRS8_DATA_DL_BYTES_PER_CALL - sizeof(OTA_LinkStats_s)];
                } PACKED ul_link_stats;
                uint8_t payload[ELRS8_DATA_DL_BYTES_PER_CALL];
            };
        } PACKED data_dl;
        /** PACKET_TYPE_AUTOTUNE **/
        struct {
            uint8_t packetType: 2,
                    free: 6;
            OTA_AutoTune_s autotune;
            uint8_t free2[ELRS8_DATA_DL_BYTES_PER_CALL - sizeof(OTA_AutoTune_s)];
        } PACKED autotune;
        /** PACKET_TYPE_DATA w/ firmwareOptions.is_airport **/
        struct {
            uint8_t packetType: 2,
                    free: 1,
                    count: 5;
            uint8_t payload[ELRS8_DATA_DL_BYTES_PER_CALL];
        } PACKED airport;
    };
    uint16_t crc;  // crc16 LittleEndian
} PACKED OTA_Packet8_s;

typedef struct {
    union {
        OTA_Packet4_s std;
        OTA_Packet8_s full;
    };
} PACKED OTA_Packet_s;

enum OtaSwitchMode_e { smWideOr8ch = 0, smHybridOr16ch = 1, sm12ch = 2 };

#if defined(ZARNITSA_SLOW_LINK)
// All selectable modes use 8-byte frames and only one SYNC switch-mode bit.
// A stored Full Res 12ch value (2) would pack Hybrid but advertise Wide.
constexpr OtaSwitchMode_e ZarnitsaSwitchMode(uint8_t stored, bool mavlink)
{
    return mavlink || stored == smHybridOr16ch ? smHybridOr16ch : smWideOr8ch;
}
#endif

extern uint8_t UID[UID_LEN];
extern elrsLinkStatistics_t linkStats;
extern bool isArmed;
#if defined(ZARNITSA_SLOW_LINK) && !defined(UNIT_TEST)
// Every working and bind profile is OTA4. Keeping both decoders in the
// interrupt path overflows ESP32 IRAM in personalised SWITCH builds.
constexpr bool OtaIsFullRes = false;
#else
extern bool OtaIsFullRes;
#endif
extern volatile uint8_t OtaNonce;
extern uint16_t OtaCrcInitializer;
extern OtaSwitchMode_e OtaSwitchModeCurrent;

void OtaUpdateCrcInitFromUid();
#if defined(ZARNITSA_SLOW_LINK) && defined(AUTO_TUNE)
void OtaSetRadioProfile(uint16_t *profile, uint8_t bytes);
#endif
uint32_t OtaGetUidSeed();
void OtaUpdateSerializers(OtaSwitchMode_e const mode, uint8_t packetSize);
bool OtaUidIsBound(const uint8_t uid[UID_LEN]);

// CRC
typedef bool (*ValidatePacketCrc_t)(OTA_Packet_s * const otaPktPtr);
typedef void (*GeneratePacketCrc_t)(OTA_Packet_s * const otaPktPtr);
extern ValidatePacketCrc_t OtaValidatePacketCrc;
extern GeneratePacketCrc_t OtaGeneratePacketCrc;
// Value is implicit leading 1, comment is Koopman formatting (implicit trailing 1) https://users.ece.cmu.edu/~koopman/crc/
#define ELRS_CRC14_POLY 0x2E57 // 0x372b
#define ELRS_CRC16_POLY 0x3D65 // 0x9eb2

#if defined(TARGET_TX) || defined(UNIT_TEST)
typedef void (*PackChannelData_t)(OTA_Packet_s * const otaPktPtr, const uint32_t *channelData, bool stubbornAck);
extern PackChannelData_t OtaPackChannelData;
#if defined(ZARNITSA_SLOW_LINK) && defined(ZN_SNAPSHOT)
void OtaPublishSnapshot(const uint32_t *channels);
#endif
#if defined(UNIT_TEST)
void OtaSetHybrid8NextSwitchIndex(uint8_t idx);
void OtaSetFullResNextChannelSet(bool next);
#endif
#endif

#if defined(TARGET_RX) || defined(UNIT_TEST)
typedef bool (*UnpackChannelData_t)(OTA_Packet_s const * const otaPktPtr, uint32_t *channelData);
extern UnpackChannelData_t OtaUnpackChannelData;
void OtaResetChannelDataComplete();
bool OtaIsChannelDataComplete(uint32_t const *channelData);
#if defined(ZARNITSA_SLOW_LINK)
// In 8-byte RC frames CH1..5 always arrive together. Each of the seven
// remaining switches has its own clock, even if the value never changes.
struct OtaChannelAges
{
    volatile uint32_t received[8] = {};
    volatile uint8_t seen = 0;

    void mark(uint32_t now, uint8_t aux)
    {
        received[0] = now;
        seen |= 1;
        if (aux < 7) // Wide index 7 is TX power, not an AUX sample
        {
            received[aux + 1] = now;
            seen |= 1U << (aux + 1);
        }
    }
};
extern OtaChannelAges otaChannelAges;
#endif
#endif

void OtaPackAirportData(OTA_Packet_s * const otaPktPtr, FIFO<AP_MAX_BUF_LEN> *inputBuffer);
void OtaUnpackAirportData(OTA_Packet_s const * const otaPktPtr, FIFO<AP_MAX_BUF_LEN> *outputBuffer);

#if defined(DEBUG_RCVR_LINKSTATS)
extern uint32_t debugRcvrLinkstatsPacketId;
#endif

#endif // H_OTA
