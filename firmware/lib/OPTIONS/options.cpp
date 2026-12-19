#include "options.h"

#include "logging.h"
#include <string.h>

#define QUOTE(arg) #arg
#define STR(macro) QUOTE(macro)
const unsigned char target_name[] = "\xBE\xEF\xCA\xFE" STR(TARGET_NAME);
const uint8_t target_name_size = sizeof(target_name);
const char commit[] {LATEST_COMMIT, 0};
#if defined(UNIT_TEST)
const char version[] = "1.2.3";
#else
const char version[] = {LATEST_VERSION, 0};
#endif

// Keep the mDNS hostnames used by PlatformIO network uploads.
#if defined(TARGET_TX)
const char *wifi_hostname = "elrs_tx";
#if defined(ZARNITSA_SLOW_LINK)
const char *wifi_ap_ssid = "Zarnitsa TX";
#else
const char *wifi_ap_ssid = "ExpressLRS TX";
#endif
#else
const char *wifi_hostname = "elrs_rx";
#if defined(ZARNITSA_SLOW_LINK)
const char *wifi_ap_ssid = "Zarnitsa RX";
#else
const char *wifi_ap_ssid = "ExpressLRS RX";
#endif
#endif
char wifiApPassword[33] = "";
const char *wifi_ap_password = wifiApPassword;

void setWifiApPassword(const char *password)
{
    if (!password)
    {
        password = "";
    }
    size_t length = 0;
    while (password[length] && length < sizeof(wifiApPassword) - 1)
    {
        length++;
    }
    memcpy(wifiApPassword, password, length);
    wifiApPassword[length] = 0;
}
const char *wifi_ap_address = "10.0.0.1";

#if defined(UNIT_TEST)
char device_name[] = DEVICE_NAME;
firmware_options_t firmwareOptions;
#else
#include <ArduinoJson.h>
#include "binding_options.h"
#include <StreamString.h>
#include <LittleFS.h>
#if defined(PLATFORM_ESP32)
#include <esp_partition.h>
#include <esp_system.h>
#include "esp_ota_ops.h"
#elif defined(PLATFORM_ESP8266)
#include <osapi.h>
#endif

char product_name[ELRSOPTS_PRODUCTNAME_SIZE+1];
char device_name[ELRSOPTS_DEVICENAME_SIZE+1];
uint32_t logo_image;

firmware_options_t firmwareOptions;

// hardware_init prototype here as it is called by options_init()
extern bool hardware_init(EspFlashStream &strmFlash);

static StreamString builtinOptions;

#if defined(ZARNITSA_RADIO_OPTIONS)
#include "zarnitsa_radio_options.h"

static ZarnitsaRadio::Values bootRadio;
static bool hasBootRadio;

bool ZarnitsaGetRadioOverride(uint16_t *values)
{
    if (!hasBootRadio || !values)
        return false;
    memcpy(values, bootRadio, sizeof(bootRadio));
    return true;
}
#endif

// Must match uid_keystream() in python/build_flags.py exactly.
// This is obfuscation, not protection from physical access: the build-time
// salt is compiled into the same image.
static void cryptUidWithSalt(uint8_t *uid, const uint8_t *salt)
{
    uint32_t seed = (uint32_t)salt[0] | ((uint32_t)salt[1] << 8) |
        ((uint32_t)salt[2] << 16) | ((uint32_t)salt[3] << 24);
    if (seed == 0)
    {
        seed = 0x9E3779B9UL;
    }
    for (int i = 0; i < 6; i++)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        uid[i] ^= (uint8_t)((seed ^ salt[4 + (i % 2)]) & 0xff);
    }
}

static void deobfuscateUid(uint8_t *uid)
{
#if defined(UID_OBF_SALT)
    const uint8_t salt[] = {UID_OBF_SALT};
    cryptUidWithSalt(uid, salt);
#endif
}

static uint32_t optionsRandom32()
{
#if defined(PLATFORM_ESP32)
    return esp_random();
#else
    return os_random();
#endif
}

// Replace doc["uid"] with an obfuscated copy under a fresh random salt kept
// next to it, so the plaintext binding never lands in the filesystem.
// The salt is not a secret: this is obfuscation, not encryption.
static void maskUidInDoc(JsonDocument &doc)
{
    uint8_t salt[6];
    for (int i = 0; i < 3; i++)
    {
        const uint32_t r = optionsRandom32();
        salt[i * 2] = (uint8_t)(r & 0xff);
        salt[i * 2 + 1] = (uint8_t)((r >> 16) & 0xff);
    }
    uint8_t masked[6];
    copyArray(doc["uid"], masked, sizeof(masked));
    cryptUidWithSalt(masked, salt);
    JsonArray uid = doc["uid"].to<JsonArray>();
    uid.clear();
    copyArray(masked, sizeof(masked), uid);
    JsonArray saltArr = doc["uid-salt"].to<JsonArray>();
    copyArray(salt, sizeof(salt), saltArr);
    doc["uid-obf"] = true;
    memset(salt, 0, sizeof(salt));
    memset(masked, 0, sizeof(masked));
}

const String& getPrivateOptions()
{
    return builtinOptions;
}

bool storePrivateOptions(const String &options)
{
    // Keep the last complete configuration if writing the replacement fails.
    if (!builtinOptions.reserve(options.length()))
        return false;
    // Persist with the UID masked; the in-RAM cache keeps the decoded copy.
    JsonDocument doc;
    String encoded = options;
    if (deserializeJson(doc, options))
        return false;
    if (!doc["uid"].isNull())
    {
        if (!BindingOptions::validUid(doc))
            return false;
        maskUidInDoc(doc);
        encoded.clear();
        if (serializeJson(doc, encoded) == 0)
            return false;
    }
    File file = LittleFS.open("/options.tmp", "w");
    if (!file)
        return false;
    const size_t bytes = file.print(encoded);
    file.close();
    if (bytes != encoded.length() || !LittleFS.rename("/options.tmp", "/options.json"))
    {
        LittleFS.remove("/options.tmp");
        return false;
    }
    builtinOptions.clear();
    return builtinOptions.concat(options);
}

void saveOptions(Stream &stream, bool customised, bool maskUid)
{
    JsonDocument doc;

    if (firmwareOptions.hasUID)
    {
        JsonArray uid = doc["uid"].to<JsonArray>();
        copyArray(firmwareOptions.uid, sizeof(firmwareOptions.uid), uid);
    }
    if (firmwareOptions.wifi_auto_on_interval != -1)
    {
        doc["wifi-on-interval"] = firmwareOptions.wifi_auto_on_interval / 1000;
    }
    if (firmwareOptions.home_wifi_ssid[0])
    {
        doc["wifi-ssid"] = firmwareOptions.home_wifi_ssid;
        doc["wifi-password"] = firmwareOptions.home_wifi_password;
    }
    #if defined(TARGET_TX)
    doc["tlm-interval"] = firmwareOptions.tlm_report_interval;
    doc["fan-runtime"] = firmwareOptions.fan_min_runtime;
    doc["unlock-higher-power"] = firmwareOptions.unlock_higher_power;
    doc["airport-uart-baud"] = firmwareOptions.uart_baud;
    #else
    doc["rcvr-uart-baud"] = firmwareOptions.uart_baud;
    doc["lock-on-first-connection"] = firmwareOptions.lock_on_first_connection;
    doc["dji-permanently-armed"] = firmwareOptions.dji_permanently_armed;
    #endif
    doc["is-airport"] = firmwareOptions.is_airport;
    doc["domain"] = firmwareOptions.domain;
    doc["customised"] = customised;
    doc["flash-discriminator"] = firmwareOptions.flash_discriminator;
#if defined(ZARNITSA_RADIO_OPTIONS)
    if (hasBootRadio)
        copyArray(bootRadio, doc["zn-radio"].to<JsonArray>());
#endif

    // The in-RAM cache keeps the decoded UID; only the persisted copy is masked
    builtinOptions.clear();
    serializeJson(doc, builtinOptions);
    if (maskUid && doc["uid"].is<JsonArray>())
    {
        maskUidInDoc(doc);
    }
    serializeJson(doc, stream);
}

void saveOptions()
{
    File options = LittleFS.open("/options.json", "w");
    saveOptions(options, true, true);
    options.close();
}

/**
 * @brief:  Checks if the strmFlash currently is pointing to something that looks like
 *          a string (not all 0xFF). Position in the stream will not be changed.
 * @return: true if appears to have a string
 */
bool options_HasStringInFlash(EspFlashStream &strmFlash)
{
    uint32_t firstBytes;
    size_t pos = strmFlash.getPosition();
    strmFlash.readBytes((uint8_t *)&firstBytes, sizeof(firstBytes));
    strmFlash.setPosition(pos);

    return firstBytes != 0xffffffff;
}

/**
 * @brief:  Internal read options from either the flash stream at the end of the sketch or the options.json file
 *          Fills the firmwareOptions variable
 * @return: true if either was able to be parsed
 */
static void options_LoadFromFlashOrFile(EspFlashStream &strmFlash)
{
    JsonDocument flashDoc;
    JsonDocument spiffsDoc;
    bool hasFlash = false;
    bool hasSpiffs = false;

    // Try OPTIONS JSON at the end of the firmware, after PRODUCTNAME DEVICENAME
    constexpr size_t optionConfigOffset = ELRSOPTS_PRODUCTNAME_SIZE + ELRSOPTS_DEVICENAME_SIZE;
    strmFlash.setPosition(optionConfigOffset);
    if (options_HasStringInFlash(strmFlash))
    {
        DeserializationError error = deserializeJson(flashDoc, strmFlash);
        if (error)
        {
            return;
        }
        hasFlash = true;
    }

    // load options.json from the SPIFFS partition
    File file = LittleFS.open("/options.json", "r");
    if (file && !file.isDirectory())
    {
        DeserializationError error = deserializeJson(spiffsDoc, file);
        if (!error)
        {
            hasSpiffs = true;
        }
    }

    JsonDocument &doc = flashDoc;
    if (hasFlash && hasSpiffs)
    {
        if (flashDoc["flash-discriminator"] == spiffsDoc["flash-discriminator"])
        {
            doc = spiffsDoc;
        }
    }
    else if (hasSpiffs)
    {
        doc = spiffsDoc;
    }

    if (BindingOptions::validUid(doc))
    {
        copyArray(doc["uid"], firmwareOptions.uid, sizeof(firmwareOptions.uid));
        if (doc["uid-obf"] | false)
        {
            if (doc["uid-salt"].is<JsonArray>())
            {
                // Salt stored next to the UID (options.json saved at runtime)
                uint8_t salt[6];
                copyArray(doc["uid-salt"], salt, sizeof(salt));
                cryptUidWithSalt(firmwareOptions.uid, salt);
                memset(salt, 0, sizeof(salt));
            }
            else
            {
                // Salt compiled into the image (options appended at build time)
                deobfuscateUid(firmwareOptions.uid);
            }
        }
        firmwareOptions.hasUID = true;
    }
    else
    {
        firmwareOptions.hasUID = false;
    }
    int32_t wifiInterval = doc["wifi-on-interval"] | -1;
    firmwareOptions.wifi_auto_on_interval = wifiInterval == -1 ? -1 : wifiInterval * 1000;
    strlcpy(firmwareOptions.home_wifi_ssid, doc["wifi-ssid"] | "", sizeof(firmwareOptions.home_wifi_ssid));
    strlcpy(firmwareOptions.home_wifi_password, doc["wifi-password"] | "", sizeof(firmwareOptions.home_wifi_password));
    #if defined(TARGET_TX)
    firmwareOptions.tlm_report_interval = doc["tlm-interval"] | 240U;
    firmwareOptions.fan_min_runtime = doc["fan-runtime"] | 30U;
    firmwareOptions.unlock_higher_power = doc["unlock-higher-power"] | false;
    #if defined(USE_AIRPORT_AT_BAUD)
    firmwareOptions.uart_baud = doc["airport-uart-baud"] | USE_AIRPORT_AT_BAUD;
    firmwareOptions.is_airport = doc["is-airport"] | true;
    #else
    firmwareOptions.uart_baud = doc["airport-uart-baud"] | 460800;
    firmwareOptions.is_airport = doc["is-airport"] | false;
    #endif
    #else
    #if defined(USE_AIRPORT_AT_BAUD)
    firmwareOptions.uart_baud = doc["rcvr-uart-baud"] | USE_AIRPORT_AT_BAUD;
    firmwareOptions.is_airport = doc["is-airport"] | true;
    #else
    firmwareOptions.uart_baud = doc["rcvr-uart-baud"] | 420000;
    firmwareOptions.is_airport = doc["is-airport"] | false;
    #endif
    firmwareOptions.lock_on_first_connection = doc["lock-on-first-connection"] | true;
    firmwareOptions.dji_permanently_armed = doc["dji-permanently-armed"] | false;
    #endif
    firmwareOptions.domain = doc["domain"] | 0;
    firmwareOptions.flash_discriminator = doc["flash-discriminator"] | 0U;
#if defined(ZARNITSA_RADIO_OPTIONS)
    hasBootRadio = false;
    if (doc["zn-radio"].is<JsonVariant>())
    {
        const char *error = ZarnitsaRadio::read(doc["zn-radio"], bootRadio);
        hasBootRadio = !error;
        if (error)
        {
            DBGLN("Rejected saved radio settings: %s", error);
        }
    }
#endif

    builtinOptions.clear();
    saveOptions(builtinOptions, doc["customised"] | false, false);
}

/**
 * @brief: Put a blank options.json into LittleFS to force all options to the coded defaults in options_LoadFromFlashOrFile()
*/
void options_SetTrueDefaults()
{
    JsonDocument doc;
    // The Regulatory Domain is retained, as there is no sensible default
    doc["domain"] = firmwareOptions.domain;
    doc["flash-discriminator"] = firmwareOptions.flash_discriminator;

    File options = LittleFS.open("/options.json", "w");
    serializeJson(doc, options);
    options.close();
}

/**
 * @brief:  Initializes product_name / device_name either from flash or static values
 * @return: true if the names came from flash, or false if the values are default
*/
static bool options_LoadProductAndDeviceName(EspFlashStream &strmFlash)
{
    if (options_HasStringInFlash(strmFlash))
    {
        strmFlash.setPosition(0);
        // Product name
        strmFlash.readBytes(product_name, ELRSOPTS_PRODUCTNAME_SIZE);
        product_name[ELRSOPTS_PRODUCTNAME_SIZE] = '\0';
        // Device name
        strmFlash.readBytes(device_name, ELRSOPTS_DEVICENAME_SIZE);
        device_name[ELRSOPTS_DEVICENAME_SIZE] = '\0';

        return true;
    }
    else
    {
        #if defined(TARGET_RX)
        strcpy(product_name, "Unified RX");
        strcpy(device_name, "Unified RX");
        #else
        strcpy(product_name, "Unified TX");
        strcpy(device_name, "Unified TX");
        #endif

        return false;
    }
}

bool options_init()
{
    debugCreateInitLogger();

    uint32_t baseAddr = 0;
#if defined(PLATFORM_ESP32)
    LittleFS.begin(true);
    const esp_partition_t *runningPart = esp_ota_get_running_partition();
    if (runningPart)
    {
        baseAddr = runningPart->address;
    }
#else
    LittleFS.begin();
    // ESP8266 sketch baseAddr is always 0
#endif

    EspFlashStream strmFlash;
    strmFlash.setBaseAddress(baseAddr + ESP.getSketchSize());

    // Product / Device Name
    options_LoadProductAndDeviceName(strmFlash);
    // options.json
    options_LoadFromFlashOrFile(strmFlash);
    // hardware.json
    bool hasHardware = hardware_init(strmFlash);
    // flash location of logo image in RGB565 format
    logo_image = baseAddr + ESP.getSketchSize() +
        ELRSOPTS_PRODUCTNAME_SIZE +
        ELRSOPTS_DEVICENAME_SIZE +
        ELRSOPTS_OPTIONS_SIZE +
        ELRSOPTS_HARDWARE_SIZE;

    debugFreeInitLogger();

    return hasHardware;
}
#endif
