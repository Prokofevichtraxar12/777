#include "AirSecret.h"

#if !defined(UNIT_TEST)

#include "targets.h"
#include <string.h>

extern void setWifiApPassword(const char *password);
#include <EEPROM.h>

#if defined(ZARNITSA_AIR_CRYPTO)
#include "AirCrypto.h"
#endif

// Past the RX/TX config record. RESERVED_EEPROM_SIZE is 1024.
static constexpr uint32_t AIR_SECRET_OFFSET = 768;

struct AirSecretRecord {
    uint8_t airKey[16];
    char wifiPass[33];
    uint8_t tag;
} __attribute__((packed));

static uint8_t airKey[16];
static char wifiPass[33];

static uint32_t chipSeed()
{
    uint32_t seed = 0x5A17C3D9UL;
#if defined(PLATFORM_ESP32)
    const uint64_t mac = ESP.getEfuseMac();
    seed ^= (uint32_t)mac ^ (uint32_t)(mac >> 32);
#elif defined(PLATFORM_ESP8266)
    seed ^= ESP.getChipId();
    seed ^= (uint32_t)ESP.getFlashChipId() << 16;
#endif
    if (seed == 0)
    {
        seed = 0x9E3779B9UL;
    }
    return seed;
}

static void maskBytes(uint8_t *data, int length, uint32_t seed)
{
    for (int i = 0; i < length; i++)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        data[i] ^= (uint8_t)(seed & 0xff);
    }
}

static uint8_t secretTag(const uint8_t *data, int length, uint32_t seed)
{
    uint8_t tag = 0xC3;
    for (int i = 0; i < length; i++)
    {
        tag = (uint8_t)((tag << 1) | (tag >> 7));
        tag ^= (uint8_t)(data[i] ^ (seed & 0xff));
        seed = (seed >> 8) | (seed << 24);
    }
    return tag;
}

static bool passwordIsKey(const char *password, const uint8_t key[16])
{
    return password && strlen(password) == 16 && memcmp(password, key, 16) == 0;
}

static void apply()
{
#if defined(ZARNITSA_AIR_CRYPTO)
    AirCrypto_SetKey(airKey);
#endif
    setWifiApPassword(wifiPass);
}

static void persist()
{
    AirSecretRecord stored;
    memcpy(stored.airKey, airKey, sizeof(stored.airKey));
    memcpy(stored.wifiPass, wifiPass, sizeof(stored.wifiPass));
    const uint32_t seed = chipSeed();
    const int covered = (int)(sizeof(stored.airKey) + sizeof(stored.wifiPass));
    stored.tag = secretTag((const uint8_t *)&stored, covered, seed);
    maskBytes((uint8_t *)&stored, covered, seed);
    const uint8_t *raw = (const uint8_t *)&stored;
    for (uint32_t i = 0; i < sizeof(stored); i++)
    {
        EEPROM.write(AIR_SECRET_OFFSET + i, raw[i]);
    }
    EEPROM.commit();
    apply();
}

void AirSecret_Load()
{
    AirSecretRecord stored;
    uint8_t *raw = (uint8_t *)&stored;
    for (uint32_t i = 0; i < sizeof(stored); i++)
    {
        raw[i] = EEPROM.read(AIR_SECRET_OFFSET + i);
    }
    const uint32_t seed = chipSeed();
    const int covered = (int)(sizeof(stored.airKey) + sizeof(stored.wifiPass));
    maskBytes(raw, covered, seed);
    memset(airKey, 0, sizeof(airKey));
    wifiPass[0] = 0;
    if (stored.tag != 0xFF && secretTag(raw, covered, seed) == stored.tag)
    {
        memcpy(airKey, stored.airKey, sizeof(airKey));
        memcpy(wifiPass, stored.wifiPass, sizeof(wifiPass));
        wifiPass[sizeof(wifiPass) - 1] = 0;
    }
    memset(&stored, 0, sizeof(stored));
    apply();
}

bool AirSecret_SetKey(const uint8_t key[16])
{
    if (!key || passwordIsKey(wifiPass, key))
    {
        return false;
    }
    memcpy(airKey, key, sizeof(airKey));
    persist();
    return true;
}

bool AirSecret_SetWifi(const char *password)
{
    if (!password)
    {
        password = "";
    }
    const size_t length = strlen(password);
    if ((length != 0 && (length < 8 || length > 32)) || passwordIsKey(password, airKey))
    {
        return false;
    }
    memset(wifiPass, 0, sizeof(wifiPass));
    memcpy(wifiPass, password, length);
    persist();
    return true;
}

#endif
