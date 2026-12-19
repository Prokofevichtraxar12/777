#include "config.h"
#include "config_legacy.h"
#include "common.h"
#include "device.h"
#include "POWERMGNT.h"
#include "OTA.h"
#include "helpers.h"
#include "logging.h"

#if defined(PLATFORM_ESP32)
#include <mbedtls/md5.h> // for SetBindPhrase()
#endif

void BindphraseConfigurable::SetBindPhrase(uint8_t *phrase, size_t phraseLen)
{
    constexpr uint8_t BIND_KEY[] = "-DMY_BINDING_PHRASE=\"";

    uint8_t UID_md5[16] {};
    // A blank binding phrase will just use the UID_md5 set to all zeroes, which is unbound
    if (phraseLen)
    {
#if defined(PLATFORM_ESP8266)
        md5_context_t md5;
        MD5Init(&md5);
        MD5Update(&md5, BIND_KEY, sizeof(BIND_KEY)-1);
        MD5Update(&md5, phrase, phraseLen);
        MD5Update(&md5, &BIND_KEY[sizeof(BIND_KEY)-2], 1); // just the " from the end
        MD5Final(UID_md5, &md5);
#elif defined(PLATFORM_ESP32)
        mbedtls_md5_context md5;
        mbedtls_md5_init(&md5);
        mbedtls_md5_update_ret(&md5, BIND_KEY, sizeof(BIND_KEY)-1);
        mbedtls_md5_update_ret(&md5, phrase, phraseLen);
        mbedtls_md5_update_ret(&md5, &BIND_KEY[sizeof(BIND_KEY)-2], 1);
        mbedtls_md5_finish_ret(&md5, UID_md5);
        mbedtls_md5_free(&md5);
#endif
    }

    // UID is the first UID_LEN of the md5
    SetUID(UID_md5);
}

#if defined(TARGET_TX)

#define ALL_CHANGED         (EVENT_CONFIG_MODEL_CHANGED | EVENT_CONFIG_VTX_CHANGED | EVENT_CONFIG_MAIN_CHANGED | EVENT_CONFIG_FAN_CHANGED | EVENT_CONFIG_MOTION_CHANGED | EVENT_CONFIG_BUTTON_CHANGED | EVENT_CONFIG_VERSION_CHANGED)

// TX setters share one event word. Some run on the other core or in the radio
// ISR, so protect only RAM edits and the commit snapshot, never NVS calls.
namespace {
#if defined(PLATFORM_ESP32)
portMUX_TYPE txConfigMux = portMUX_INITIALIZER_UNLOCKED;
#endif
struct TxConfigGuard
{
#if defined(PLATFORM_ESP32)
    TxConfigGuard() { portENTER_CRITICAL_SAFE(&txConfigMux); }
    ~TxConfigGuard() { portEXIT_CRITICAL_SAFE(&txConfigMux); }
#else
    TxConfigGuard() {}
#endif
};
}

// Really awful but safe(?) type punning of model_config_t/v6_model_config_t to and from uint32_t
template<class T> static const void U32_to_Model(uint32_t const u32, T * const model)
{
    union {
        union {
            T model;
            uint8_t padding[sizeof(uint32_t)-sizeof(T)];
        } val;
        uint32_t u32;
    } converter = { .u32 = u32 };

    *model = converter.val.model;
}

template<class T> static const uint32_t Model_to_U32(T const * const model)
{
    // clear the entire union because the assignment will only fill sizeof(T)
    union {
        union {
            T model;
            uint8_t padding[sizeof(uint32_t)-sizeof(T)];
        } val;
        uint32_t u32;
    } converter = { 0 };

    converter.val.model = *model;
    return converter.u32;
}

static uint8_t RateV6toV7(uint8_t rateV6)
{
#if defined(RADIO_SX127X) || defined(RADIO_LR1121)
    if (rateV6 == 0)
    {
        // 200Hz stays same
        return 0;
    }

    // 100Hz, 50Hz, 25Hz all move up one
    // to make room for 100Hz Full
    return rateV6 + 1;
#else // RADIO_2400
    switch (rateV6)
    {
        case 0: return 4; // 500Hz
        case 1: return 6; // 250Hz
        case 2: return 7; // 150Hz
        case 3: return 9; // 50Hz
        default: return 4; // 500Hz
    }
#endif // RADIO_2400
}

static uint8_t RatioV6toV7(uint8_t ratioV6)
{
    // All shifted up for Std telem
    return ratioV6 + 1;
}

static uint8_t SwitchesV6toV7(uint8_t switchesV6)
{
    // 0 was removed, Wide(2) became 0, Hybrid(1) became 1
    switch (switchesV6)
    {
        case 1: return (uint8_t)smHybridOr16ch;
        case 2:
        default:
            return (uint8_t)smWideOr8ch;
    }
}

static void ModelV6toV7(v6_model_config_t const * const v6, v7_model_config_t * const v7)
{
    v7->rate = RateV6toV7(v6->rate);
    v7->tlm = RatioV6toV7(v6->tlm);
    v7->power = v6->power;
    v7->switchMode = SwitchesV6toV7(v6->switchMode);
    v7->modelMatch = v6->modelMatch;
    v7->dynamicPower = v6->dynamicPower;
    v7->boostChannel = v6->boostChannel;
}

static void ModelV7toV8(v7_model_config_t const * const v7, model_config_t * const v8)
{
    uint8_t newRate = v7->rate;
#if defined(RADIO_LR1121)
    switch (newRate)
    {
        case 0: newRate = 3; break; // lora 900 200Hz
        case 1: newRate = 4; break; // lora 900 100Hz Full
        case 2: newRate = 5; break; // lora 900 100Hz
        case 3: newRate = 6; break; // lora 900 50Hz
        case 4: newRate = 12; break; // lora 2.4 500Hz
        case 5: newRate = 13; break; // lora 2.4 333Hz Full
        case 6: newRate = 14; break; // lora 2.4 250Hz
        case 7: newRate = 15; break; // lora 2.4 150Hz
        case 8: newRate = 16; break; // lora 2.4 100Hz Full
        case 9: newRate = 17; break; // lora 2.4 50Hz
        case 10: newRate = 18; break; // lora dual 150Hz
        case 11: newRate = 19; break; // lora dual 100Hz Full
        case 12: newRate = 1; break; // lora 900 250Hz
        case 13: newRate = 2; break; // lora 900 200Hz Full
        case 14: newRate = 10; break; // fsk 2.4 500Hz dvda
        case 15: newRate = 0; break; // fsk 900 1000Hz
    }
#endif
    v8->rate = newRate;
    v8->tlm = v7->tlm;
    v8->power = v7->power;
    v8->switchMode = v7->switchMode;
    v8->boostChannel = v7->boostChannel;
    v8->dynamicPower = v7->dynamicPower;
    v8->modelMatch = v7->modelMatch;
    v8->txAntenna = v7->txAntenna;
    v8->ptrStartChannel = v7->ptrStartChannel;
    v8->ptrEnableChannel = v7->ptrEnableChannel;
    v8->linkMode = v7->linkMode;
}

TxConfig::TxConfig() :
    BindphraseConfigurable(), m_model(m_config.model_config)
{
}

#if defined(PLATFORM_ESP32)
void TxConfig::Load()
{
    m_modified = 0;

    // Initialize NVS
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK( err );
    ESP_ERROR_CHECK(nvs_open("ELRS", NVS_READWRITE, &handle));

    // Try to load the version and make sure it is a TX config
    uint32_t version = 0;
    if (nvs_get_u32(handle, "tx_version", &version) == ESP_OK && ((version & CONFIG_MAGIC_MASK) == TX_CONFIG_MAGIC))
        version = version & ~CONFIG_MAGIC_MASK;
    DBGLN("Config version %u", version);

    // Can't upgrade from version <5, or when flashing a previous version, just use defaults.
    if (version < 5 || version > TX_CONFIG_VERSION)
    {
        SetDefaults(true);
        return;
    }

    SetDefaults(false);

    uint32_t value;
    uint8_t value8;
    // vtx (v5)
    if (nvs_get_u32(handle, "vtx", &value) == ESP_OK)
    {
        m_config.vtxBand = value >> 24;
        m_config.vtxChannel = value >> 16;
        m_config.vtxPower = value >> 8;
        m_config.vtxPitmode = value;
    }

    // fanthresh (v5)
    if (nvs_get_u8(handle, "fanthresh", &value8) == ESP_OK)
        m_config.powerFanThreshold = value8;

    // Both of these were added to config v5 without incrementing the version
    if (nvs_get_u32(handle, "fan", &value) == ESP_OK)
        m_config.fanMode = value;
    if (nvs_get_u32(handle, "motion", &value) == ESP_OK)
        m_config.motionMode = value;

    if (version >= 6)
    {
        // dvr (v6)
        if (nvs_get_u8(handle, "dvraux", &value8) == ESP_OK)
            m_config.dvrAux = value8;
        if (nvs_get_u8(handle, "dvrstartdelay", &value8) == ESP_OK)
            m_config.dvrStartDelay = value8;
        if (nvs_get_u8(handle, "dvrstopdelay", &value8) == ESP_OK)
            m_config.dvrStopDelay = value8;
    }
    else
    {
        // Need to write the dvr defaults
        m_modified |= EVENT_CONFIG_MAIN_CHANGED;
    }

    if (version >= 7) {
        // load button actions
        if (nvs_get_u32(handle, "button1", &value) == ESP_OK)
            m_config.buttonColors[0].raw = value;
        if (nvs_get_u32(handle, "button2", &value) == ESP_OK)
            m_config.buttonColors[1].raw = value;
        // backpackdisable was actually added after 7, but if not found will default to 0 (enabled)
        if (nvs_get_u8(handle, "backpackdisable", &value8) == ESP_OK)
            m_config.backpackDisable = value8;
        if (nvs_get_u8(handle, "backpacktlmen", &value8) == ESP_OK)
            m_config.backpackTlmMode = value8;
    }

    for(unsigned i=0; i<CONFIG_TX_MODEL_CNT; i++)
    {
        char model[10] = "model";
        itoa(i, model+5, 10);
#if defined(ZARNITSA_SLOW_LINK)
        // The same numeric indices mean completely different rates in stock
        // ELRS. Keep its model for rollback and import non-rate settings once.
        if (version == TX_CONFIG_VERSION)
        {
            char slowModel[10] = "znmod";
            itoa(i, slowModel+5, 10);
            if (nvs_get_u32(handle, slowModel, &value) == ESP_OK)
            {
                U32_to_Model(value, &m_config.model_config[i]);
                continue;
            }
        }
#endif
        if (nvs_get_u32(handle, model, &value) == ESP_OK)
        {
            // Chaining update, last calls nvs_set_u32, all others set `value`
            if (version == 6)
            {
                // Upgrade v6 to v7
                v6_model_config_t v6model;
                U32_to_Model(value, &v6model);
                v7_model_config_t v7Model;
                ModelV6toV7(&v6model, &v7Model);
                value = Model_to_U32(&v7Model);
            }

            if (version <= 7)
            {
                // Upgrade v7 to v8
                v7_model_config_t v7model;
                U32_to_Model(value, &v7model);
                model_config_t * const newModel = &m_config.model_config[i];
                ModelV7toV8(&v7model, newModel);
                nvs_set_u32(handle, model, Model_to_U32(newModel));
            }

            if (version == TX_CONFIG_VERSION)
            {
                U32_to_Model(value, &m_config.model_config[i]);
            }

            // validate the currently selected rate is supported by the hardware and choose an appropriate default if not
            if (!isSupportedRFRate(m_config.model_config[i].rate)) {
                m_config.model_config[i].rate = enumRatetoIndexSafe(POWER_OUTPUT_VALUES_COUNT == 0 ? RATE_LORA_2G4_250HZ : RATE_LORA_900_200HZ);
                nvs_set_u32(handle, model, Model_to_U32(&m_config.model_config[i]));
            }
#if defined(ZARNITSA_SLOW_LINK)
            m_config.model_config[i].rate = Zarnitsa::defaultRate;
#endif
        }
    } // for each model

    if (version != TX_CONFIG_VERSION)
    {
        m_modified |= EVENT_CONFIG_VERSION_CHANGED;
        Commit();
    }
}
#else  // ESP8266
void TxConfig::Load()
{
    m_modified = 0;
    m_eeprom->Get(0, m_config);

    uint32_t version = 0;
    if ((m_config.version & CONFIG_MAGIC_MASK) == TX_CONFIG_MAGIC)
        version = m_config.version & ~CONFIG_MAGIC_MASK;
    DBGLN("Config version %u", version);

    // If version is current, all done
    if (version == TX_CONFIG_VERSION)
        return;

    // Can't upgrade from version <5, or when flashing a previous version, just use defaults.
    if (version < 5 || version > TX_CONFIG_VERSION)
    {
        SetDefaults(true);
        return;
    }

    // Upgrade EEPROM, starting with defaults
    SetDefaults(false);

    if (version == 5)
    {
        UpgradeEepromV5ToV6();
        version = 6;
    }

    if (version == 6)
    {
        UpgradeEepromV6ToV7();
        version = 7;
    }

    if (version == 7)
    {
        UpgradeEepromV7ToV8();
    }
}

void TxConfig::UpgradeEepromV5ToV6()
{
    v5_tx_config_t v5Config;
    v6_tx_config_t v6Config = { 0 }; // default the new fields to 0

    // Populate the prev version struct from eeprom
    m_eeprom->Get(0, v5Config);

    // Copy prev values to current config struct
    // This only workse because v5 and v6 are the same up to the new fields
    // which have already been set to 0
    memcpy(&v6Config, &v5Config, sizeof(v5Config));
    v6Config.version = 6U | TX_CONFIG_MAGIC;
    m_eeprom->Put(0, v6Config);
    m_eeprom->Commit();
}

void TxConfig::UpgradeEepromV6ToV7()
{
    v6_tx_config_t v6Config;
    v7_tx_config_t v7Config = { 0 }; // default the new fields to 0

    // Populate the prev version struct from eeprom
    m_eeprom->Get(0, v6Config);

    // Manual field copying as some fields have moved
    #define LAZY(member) v7Config.member = v6Config.member
    LAZY(vtxBand);
    LAZY(vtxChannel);
    LAZY(vtxPower);
    LAZY(vtxPitmode);
    LAZY(powerFanThreshold);
    LAZY(fanMode);
    LAZY(motionMode);
    LAZY(dvrAux);
    LAZY(dvrStartDelay);
    LAZY(dvrStopDelay);
    #undef LAZY

    for (unsigned i=0; i<CONFIG_TX_MODEL_CNT; i++)
    {
        ModelV6toV7(&v6Config.model_config[i], &v7Config.model_config[i]);
    }

    m_modified = ALL_CHANGED;

    // Full Commit now
    m_config.version = 7U | TX_CONFIG_MAGIC;
    m_eeprom->Put(0, v7Config);
    m_eeprom->Commit();
}

void TxConfig::UpgradeEepromV7ToV8()
{
    v7_tx_config_t v7Config;
    m_eeprom->Get(0, v7Config);

    // Manual field copying as some fields were removed
    #define LAZY(member) m_config.member = v7Config.member
    LAZY(vtxBand);
    LAZY(vtxChannel);
    LAZY(vtxPower);
    LAZY(vtxPitmode);
    LAZY(powerFanThreshold);
    LAZY(fanMode);
    LAZY(motionMode);
    LAZY(dvrAux);
    LAZY(dvrStartDelay);
    LAZY(dvrStopDelay);
    #undef LAZY

    for (unsigned i=0; i<CONFIG_TX_MODEL_CNT; i++)
    {
        ModelV7toV8(&v7Config.model_config[i], &m_config.model_config[i]);
    }

    m_modified = ALL_CHANGED;

    // Full Commit now
    m_config.version = 8U | TX_CONFIG_MAGIC;
    Commit();
}
#endif

bool TxConfig::IsModified() const
{
#if defined(PLATFORM_ESP32)
    TxConfigGuard guard;
    // A scheduled reboot must still wait for the in-flight NVS write.
    if (m_committing)
        return true;
#endif
    return m_modified != 0;
}

bool TxConfig::CommitReady(uint32_t now) const
{
#if defined(PLATFORM_ESP32)
    TxConfigGuard guard;
    // A failed store must not turn every loop iteration into a flash write.
    return !m_committing && (!m_writeFailed || uint32_t(now - m_lastFailureMs) >= 1000U);
#else
    (void)now;
    return true;
#endif
}

uint32_t
TxConfig::Commit()
{
#if defined(PLATFORM_ESP32)
    // Take this batch before the first blocking write. Even another edit to
    // the same model must remain pending for the next scheduled commit.
    tx_config_t snapshot;
    uint32_t changes;
    uint64_t dirtyModels;
    {
        TxConfigGuard guard;
        if (!m_modified || m_committing)
            return 0;
        m_committing = true;
        snapshot = m_config;
        changes = m_modified;
        dirtyModels = m_dirtyModels;
        m_modified = 0;
        m_dirtyModels = 0;
    }
    esp_err_t result = ESP_OK;
    auto put32 = [&](const char *key, uint32_t value) {
        if (result == ESP_OK)
            result = nvs_set_u32(handle, key, value);
    };
    auto put8 = [&](const char *key, uint8_t value) {
        if (result == ESP_OK)
            result = nvs_set_u8(handle, key, value);
    };
    for (unsigned i = 0; i < CONFIG_TX_MODEL_CNT; ++i)
    {
        if (!(dirtyModels & (1ULL << i)))
            continue;
#if defined(ZARNITSA_SLOW_LINK)
        char model[10] = "znmod";
#else
        char model[10] = "model";
#endif
        itoa(i, model+5, 10);
        put32(model, Model_to_U32(&snapshot.model_config[i]));
    }
    if (changes & EVENT_CONFIG_VTX_CHANGED)
    {
        uint32_t value =
            snapshot.vtxBand << 24 |
            snapshot.vtxChannel << 16 |
            snapshot.vtxPower << 8 |
            snapshot.vtxPitmode;
        put32("vtx", value);
    }
    if (changes & EVENT_CONFIG_FAN_CHANGED)
    {
        uint32_t value = snapshot.fanMode;
        put32("fan", value);
        put8("fanthresh", snapshot.powerFanThreshold);
    }
    if (changes & EVENT_CONFIG_MOTION_CHANGED)
    {
        uint32_t value = snapshot.motionMode;
        put32("motion", value);
    }
    if (changes & EVENT_CONFIG_MAIN_CHANGED)
    {
        put8("backpackdisable", snapshot.backpackDisable);
        put8("backpacktlmen", snapshot.backpackTlmMode);
        put8("dvraux", snapshot.dvrAux);
        put8("dvrstartdelay", snapshot.dvrStartDelay);
        put8("dvrstopdelay", snapshot.dvrStopDelay);
    }
    if (changes & EVENT_CONFIG_BUTTON_CHANGED)
    {
        put32("button1", snapshot.buttonColors[0].raw);
        put32("button2", snapshot.buttonColors[1].raw);
    }
    if (changes & EVENT_CONFIG_VERSION_CHANGED)
    {
        put32("tx_version", snapshot.version);
    }
    if (result == ESP_OK)
        result = nvs_commit(handle);
    {
        TxConfigGuard guard;
        m_committing = false;
        m_writeFailed = result != ESP_OK;
        if (m_writeFailed)
        {
            // Retry the current values, not the old snapshot. A concurrent
            // edit to another model must remain pending as well.
            m_dirtyModels |= dirtyModels;
            m_modified |= changes;
            m_lastFailureMs = millis();
            changes = 0;
        }
    }
    if (result != ESP_OK)
        DBGLN("TX config not saved: %d", result);
#else
    if (!m_modified)
    {
        DBGLN("No changes");
        return 0;
    }
    // Write the struct to eeprom
    m_eeprom->Put(0, m_config);
    m_eeprom->Commit();
    uint32_t changes = m_modified;
    m_modified = 0;
#endif
    return changes;
}

void TxConfig::MarkModelChanged()
{
    m_modified |= EVENT_CONFIG_MODEL_CHANGED;
#if defined(PLATFORM_ESP32)
    m_dirtyModels |= 1ULL << (m_model - m_config.model_config);
#endif
}

// Setters
void
TxConfig::SetRate(uint8_t rate)
{
#if defined(ZARNITSA_SLOW_LINK)
    if (!Zarnitsa::maySelect(rate, isArmed))
        return;
#endif
    TxConfigGuard guard;
    if (GetRate() != rate)
    {
        m_model->rate = rate;
        MarkModelChanged();
    }
}

void
TxConfig::SetTlm(uint8_t tlm)
{
#if defined(ZARNITSA_SLOW_LINK)
    if (tlm != TLM_RATIO_STD && (tlm < TLM_RATIO_1_16 || tlm > TLM_RATIO_1_2))
        return;
#endif
    TxConfigGuard guard;
    if (GetTlm() != tlm)
    {
        m_model->tlm = tlm;
        MarkModelChanged();
    }
}

void
TxConfig::SetPower(uint8_t power)
{
    TxConfigGuard guard;
    if (m_model->power != power)
    {
        m_model->power = power;
        MarkModelChanged();
    }
}

void
TxConfig::SetDynamicPower(bool dynamicPower)
{
    TxConfigGuard guard;
    if (m_model->dynamicPower != dynamicPower)
    {
        m_model->dynamicPower = dynamicPower;
        MarkModelChanged();
    }
}

void
TxConfig::SetBoostChannel(uint8_t boostChannel)
{
    TxConfigGuard guard;
    if (GetBoostChannel() != boostChannel)
    {
        m_model->boostChannel = boostChannel;
        MarkModelChanged();
    }
}

void
TxConfig::SetSwitchMode(uint8_t switchMode)
{
    TxConfigGuard guard;
#if defined(ZARNITSA_SLOW_LINK)
    switchMode = ZarnitsaSwitchMode(switchMode, GetLinkMode() == TX_MAVLINK_MODE);
#endif
    if (GetSwitchMode() != switchMode)
    {
        m_model->switchMode = switchMode;
        MarkModelChanged();
    }
}

void
TxConfig::SetAntennaMode(uint8_t txAntenna)
{
    TxConfigGuard guard;
    if (GetAntennaMode() != txAntenna)
    {
        m_model->txAntenna = txAntenna;
        MarkModelChanged();
    }
}

void
TxConfig::SetLinkMode(uint8_t linkMode)
{
    TxConfigGuard guard;
    if (GetLinkMode() != linkMode)
    {
        m_model->linkMode = linkMode;

        if (linkMode == TX_MAVLINK_MODE)
        {
            m_model->tlm = TLM_RATIO_1_2;
            m_model->switchMode = smHybridOr16ch; // Force Hybrid / 16ch/2 switch modes for mavlink
        }
        MarkModelChanged();
        m_modified |= EVENT_CONFIG_MAIN_CHANGED;
    }
}

void
TxConfig::SetModelMatch(bool modelMatch)
{
    TxConfigGuard guard;
    if (GetModelMatch() != modelMatch)
    {
        m_model->modelMatch = modelMatch;
        MarkModelChanged();
    }
}

void
TxConfig::SetVtxBand(uint8_t vtxBand)
{
    TxConfigGuard guard;
    if (m_config.vtxBand != vtxBand)
    {
        m_config.vtxBand = vtxBand;
        m_modified |= EVENT_CONFIG_VTX_CHANGED;
    }
}

void
TxConfig::SetVtxChannel(uint8_t vtxChannel)
{
    TxConfigGuard guard;
    if (m_config.vtxChannel != vtxChannel)
    {
        m_config.vtxChannel = vtxChannel;
        m_modified |= EVENT_CONFIG_VTX_CHANGED;
    }
}

void
TxConfig::SetVtxPower(uint8_t vtxPower)
{
    TxConfigGuard guard;
    if (m_config.vtxPower != vtxPower)
    {
        m_config.vtxPower = vtxPower;
        m_modified |= EVENT_CONFIG_VTX_CHANGED;
    }
}

void
TxConfig::SetVtxPitmode(uint8_t vtxPitmode)
{
    TxConfigGuard guard;
    if (m_config.vtxPitmode != vtxPitmode)
    {
        m_config.vtxPitmode = vtxPitmode;
        m_modified |= EVENT_CONFIG_VTX_CHANGED;
    }
}

void
TxConfig::SetPowerFanThreshold(uint8_t powerFanThreshold)
{
    TxConfigGuard guard;
    if (m_config.powerFanThreshold != powerFanThreshold)
    {
        m_config.powerFanThreshold = powerFanThreshold;
        m_modified |= EVENT_CONFIG_FAN_CHANGED;
    }
}

void
TxConfig::SetStorageProvider(ELRS_EEPROM *eeprom)
{
    if (eeprom)
    {
        m_eeprom = eeprom;
    }
}

void
TxConfig::SetFanMode(uint8_t fanMode)
{
    TxConfigGuard guard;
    if (m_config.fanMode != fanMode)
    {
        m_config.fanMode = fanMode;
        m_modified |= EVENT_CONFIG_FAN_CHANGED;
    }
}

void
TxConfig::SetMotionMode(uint8_t motionMode)
{
    TxConfigGuard guard;
    if (m_config.motionMode != motionMode)
    {
        m_config.motionMode = motionMode;
        m_modified |= EVENT_CONFIG_MOTION_CHANGED;
    }
}

void
TxConfig::SetDvrAux(uint8_t dvrAux)
{
    TxConfigGuard guard;
    if (GetDvrAux() != dvrAux)
    {
        m_config.dvrAux = dvrAux;
        m_modified |= EVENT_CONFIG_MAIN_CHANGED;
    }
}

void
TxConfig::SetDvrStartDelay(uint8_t dvrStartDelay)
{
    TxConfigGuard guard;
    if (GetDvrStartDelay() != dvrStartDelay)
    {
        m_config.dvrStartDelay = dvrStartDelay;
        m_modified |= EVENT_CONFIG_MAIN_CHANGED;
    }
}

void
TxConfig::SetDvrStopDelay(uint8_t dvrStopDelay)
{
    TxConfigGuard guard;
    if (GetDvrStopDelay() != dvrStopDelay)
    {
        m_config.dvrStopDelay = dvrStopDelay;
        m_modified |= EVENT_CONFIG_MAIN_CHANGED;
    }
}

void
TxConfig::SetBackpackDisable(bool backpackDisable)
{
    TxConfigGuard guard;
    if (m_config.backpackDisable != backpackDisable)
    {
        m_config.backpackDisable = backpackDisable;
        m_modified |= EVENT_CONFIG_MAIN_CHANGED;
    }
}

void
TxConfig::SetBackpackTlmMode(uint8_t mode)
{
    TxConfigGuard guard;
    if (m_config.backpackTlmMode != mode)
    {
        m_config.backpackTlmMode = mode;
        m_modified |= EVENT_CONFIG_MAIN_CHANGED;
    }
}

void
TxConfig::SetButtonActions(uint8_t button, tx_button_color_t *action)
{
    TxConfigGuard guard;
    if (m_config.buttonColors[button].raw != action->raw) {
        m_config.buttonColors[button].raw = action->raw;
        m_modified |= EVENT_CONFIG_BUTTON_CHANGED;
    }
}

void
TxConfig::SetPTRStartChannel(uint8_t ptrStartChannel)
{
    TxConfigGuard guard;
    if (ptrStartChannel != m_model->ptrStartChannel) {
        m_model->ptrStartChannel = ptrStartChannel;
        MarkModelChanged();
    }
}

void
TxConfig::SetPTREnableChannel(uint8_t ptrEnableChannel)
{
    TxConfigGuard guard;
    if (ptrEnableChannel != m_model->ptrEnableChannel) {
        m_model->ptrEnableChannel = ptrEnableChannel;
        MarkModelChanged();
    }
}

void
TxConfig::SetDefaults(bool commit)
{
    // Set defaults for button 1
    tx_button_color_t default_actions1 = {
        .val = {
            .color = 226,   // R:255 G:0 B:182
            .actions = {
                {false, 2, ACTION_BIND},
                {true, 0, ACTION_INCREASE_POWER}
            }
        }
    };

    // Set defaults for button 2
    tx_button_color_t default_actions2 = {
        .val = {
            .color = 3,     // R:0 G:0 B:255
            .actions = {
                {false, 1, ACTION_GOTO_VTX_CHANNEL},
                {true, 0, ACTION_SEND_VTX}
            }
        }
    };

    model_config_t defaultModel{};
#if defined(RADIO_SX127X)
    defaultModel.rate = enumRatetoIndexSafe(RATE_LORA_900_200HZ);
#elif defined(RADIO_LR1121)
    defaultModel.rate = enumRatetoIndexSafe(POWER_OUTPUT_VALUES_COUNT == 0 ? RATE_LORA_2G4_250HZ : RATE_LORA_900_200HZ);
#elif defined(ZARNITSA_SLOW_LINK)
    defaultModel.rate = Zarnitsa::defaultRate;
#elif defined(RADIO_SX128X)
    defaultModel.rate = enumRatetoIndexSafe(RATE_LORA_2G4_250HZ);
#endif
    defaultModel.power = POWERMGNT::getDefaultPower();

    {
        TxConfigGuard guard;
        memset(&m_config, 0, sizeof(m_config));
        m_config.version = TX_CONFIG_VERSION | TX_CONFIG_MAGIC;
        m_config.powerFanThreshold = PWR_250mW;
        m_config.buttonColors[0].raw = default_actions1.raw;
        m_config.buttonColors[1].raw = default_actions2.raw;
        for (auto &model : m_config.model_config)
            model = defaultModel;
        m_model = m_config.model_config;
        m_modified = commit ? ALL_CHANGED : 0;
#if defined(PLATFORM_ESP32)
        // A reset replaces all slots, including all-zero defaults. Load writes none.
        m_dirtyModels = commit ? UINT64_MAX : 0;
#endif
    }
    if (commit)
    {
        Commit();
    }
}

/**
 * Sets ModelId used for subsequent per-model config gets
 * Returns: true if the model has changed
 **/
bool
TxConfig::SetModelId(uint8_t modelId)
{
    if (modelId >= CONFIG_TX_MODEL_CNT)
        return false;
    TxConfigGuard guard;
    model_config_t *newModel = &m_config.model_config[modelId];
    if (newModel != m_model)
    {
        m_model = newModel;
        return true;
    }

    return false;
}

void TxConfig::SetUID(uint8_t uid[UID_LEN])
{
    // The UID is only stored in the options.json, not in nvs/eeprom like on the RX
    // Emulate the setting as a config setting to have the same access method as the RX
    firmwareOptions.hasUID = OtaUidIsBound(uid);
    memcpy(firmwareOptions.uid, uid, UID_LEN);
    saveOptions();
}

#endif

/////////////////////////////////////////////////////

#if defined(TARGET_RX)

#if defined(PLATFORM_ESP8266)
#include "flash_hal.h"
#endif

#define CONFCOPY(member) m_config.member = old.member

RxConfig::RxConfig()
    : BindphraseConfigurable()
{
}

// The bound UID is kept masked in the eeprom/NVS region under a keystream
// derived from chip-unique IDs and the flash discriminator, so a raw flash
// dump does not reveal it without the exact chip it was written on.
// Obfuscation is not encryption; it only frustrates offline image analysis.
static uint32_t configUidKeySeed(const rx_config_t &cfg)
{
    uint32_t seed = 0x5A17C3D9UL ^ cfg.flash_discriminator;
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

static void cryptConfigUid(uint8_t *uid, uint32_t seed)
{
    for (int i = 0; i < UID_LEN; i++)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        uid[i] ^= (uint8_t)(seed & 0xff);
    }
}

// Tag of the plaintext UID under the current chip key. A config cloned onto a
// different chip decodes to garbage, which this tag detects on Load().
static uint8_t configUidTag(const uint8_t *uid, uint32_t seed)
{
    uint8_t tag = 0xC3;
    for (int i = 0; i < UID_LEN; i++)
    {
        tag = (uint8_t)((tag << 1) | (tag >> 7));
        tag ^= (uint8_t)(uid[i] ^ (seed & 0xff));
        seed = (seed >> 8) | (seed << 24);
    }
    return tag;
}

void RxConfig::Load()
{
    m_modified = 0;
    m_eeprom->Get(0, m_config);

    uint32_t version = 0;
    if ((m_config.version & CONFIG_MAGIC_MASK) == RX_CONFIG_MAGIC)
        version = m_config.version & ~CONFIG_MAGIC_MASK;
    DBGLN("Config version %u", version);

    // If version is current, all done
    if (version == RX_CONFIG_VERSION)
    {
        // The UID is stored masked under a chip-unique key (see Commit())
        const uint32_t seed = configUidKeySeed(m_config);
        const uint8_t storedTag = m_config.unused_padding;
        cryptConfigUid(m_config.uid, seed);
        if (configUidTag(m_config.uid, seed) != storedTag)
        {
            // Config was written by a different chip (cloned flash): the
            // decoded UID is garbage, drop it and rebind from the flashed
            // options if the image carries a binding
            memset(m_config.uid, 0, UID_LEN);
            m_config.flash_discriminator = 0;
            m_modified = EVENT_CONFIG_UID_CHANGED;
        }
        // Previous builds ignored volatile IDs on boot but still persisted
        // them. Rewrite the old record once, retaining the chip-specific mask.
        if (VolatileBinding::clearStoredUid(m_config))
            m_modified = EVENT_CONFIG_UID_CHANGED;
        CheckUpdateFlashedUid(false);
        // Persist the cleared UID if the tag check dropped it and there was
        // no flashed binding to restore
        Commit();
        return;
    }

    // Can't upgrade from version <4, or when flashing a previous version, just use defaults.
    if (version < 4 || version > RX_CONFIG_VERSION)
    {
        SetDefaults(true);
        CheckUpdateFlashedUid(true);
        return;
    }

    // Upgrade EEPROM, load defaults then load the old values into it
    SetDefaults(false);
    switch (version)
    {
        case 4:
            UpgradeEepromV4(); break;
        case 5:
            UpgradeEepromV5(); break;
        case 6:
            UpgradeEepromV6(); break;
        case 7: // fallthrough
        case 8:
            UpgradeEepromV7V8(version); break;
        case 9: // fallthrough
        case 10:
            UpgradeEepromV9V10(version); break;
        case 11:
            UpgradeEepromV11(); break;
    }
    m_modified = EVENT_CONFIG_MODEL_CHANGED; // anything to force write
    // A v11 record was copied verbatim, including its old discriminator.
    // Use the newly flashed binding on this boot, not only after a restart.
    CheckUpdateFlashedUid(false);
    Commit();
}

void RxConfig::CheckUpdateFlashedUid(bool skipDescrimCheck)
{
    // No binding phrase flashed, nothing to do
    if (!firmwareOptions.hasUID)
        return;
    // If already copied binding info, do not replace
    if (!skipDescrimCheck && m_config.flash_discriminator == firmwareOptions.flash_discriminator)
        return;

    // Save the new UID along with this discriminator to prevent resetting every boot
    SetUID(firmwareOptions.uid);
    m_config.flash_discriminator = firmwareOptions.flash_discriminator;
    // Reset the power on counter because this is following a flash, may have taken a few boots to flash
    m_config.powerOnCounter = 0;
    // SetUID should set this but just in case that gets removed, flash_discriminator needs to be saved
    m_modified = EVENT_CONFIG_UID_CHANGED;

    Commit();
}

static unsigned toFailsafeV10(unsigned oldFailsafe)
{
    // the old failsafe was 988+value, new is 476+value
    return oldFailsafe + (US_CHANNEL_VALUE_STD_MIN - US_CHANNEL_VALUE_MIN);
}

/**
 * @brief Convert rx_config_pwm_t.mode to what should be its current value, taking
 * into account every time some jerk inserted a value in the middle instead of the end
 * (eServoOutputMode)
 */
static uint8_t toServoOutputModeCurrent(uint8_t verStart, uint8_t mode)
{
    // somDShot
    if (verStart < 8 && mode > somOnOff)
        mode += 1;
    // somDShot3D
    if (verStart < 11 && mode > somDShot)
        mode += 1;
    return mode;
}

// ========================================================
// V4 Upgrade

static void PwmConfigV4(v4_rx_config_pwm_t const * const v4, rx_config_pwm_t * const current)
{
    current->val.failsafe = toFailsafeV10(v4->val.failsafe);
    current->val.inputChannel = v4->val.inputChannel;
    current->val.inverted = v4->val.inverted;
}

void RxConfig::UpgradeEepromV4()
{
    v4_rx_config_t old;
    m_eeprom->Get(0, old);

    UpgradeUid(nullptr, old.isBound ? old.uid : nullptr);
    CONFCOPY(modelId);
    // OG PWMP had only 8 channels
    for (unsigned ch=0; ch<8; ++ch)
        PwmConfigV4(&old.pwmChannels[ch], &m_config.pwmChannels[ch]);
}

// ========================================================
// V5 Upgrade

static void PwmConfigV5(v5_rx_config_pwm_t const * const v5, rx_config_pwm_t * const current)
{
    current->val.failsafe = toFailsafeV10(v5->val.failsafe);
    current->val.inputChannel = v5->val.inputChannel;
    current->val.inverted = v5->val.inverted;
    current->val.narrow = v5->val.narrow;
    current->val.mode = v5->val.mode;
    if (v5->val.mode > som400Hz)
    {
        current->val.mode += 1;
    }
}

void RxConfig::UpgradeEepromV5()
{
    v5_rx_config_t old;
    m_eeprom->Get(0, old);

    UpgradeUid(old.onLoan ? old.loanUID : nullptr, old.isBound ? old.uid : nullptr);
    m_config.vbat.scale = old.vbatScale;
    CONFCOPY(power);
    CONFCOPY(antennaMode);
    CONFCOPY(forceTlmOff);
    CONFCOPY(rateInitialIdx);
    CONFCOPY(modelId);
    for (unsigned ch=0; ch<16; ++ch)
        PwmConfigV5(&old.pwmChannels[ch], &m_config.pwmChannels[ch]);
}

// ========================================================
// V6 Upgrade

static void PwmConfigV6(v6_rx_config_pwm_t const * const v6, rx_config_pwm_t * const current)
{
    current->val.failsafe = toFailsafeV10(v6->val.failsafe);
    current->val.inputChannel = v6->val.inputChannel;
    current->val.inverted = v6->val.inverted;
    current->val.narrow = v6->val.narrow;
    current->val.mode = v6->val.mode;
}

void RxConfig::UpgradeEepromV6()
{
    v6_rx_config_t old;
    m_eeprom->Get(0, old);

    UpgradeUid(old.onLoan ? old.loanUID : nullptr, old.isBound ? old.uid : nullptr);
    m_config.vbat.scale = old.vbatScale;
    CONFCOPY(power);
    CONFCOPY(antennaMode);
    CONFCOPY(forceTlmOff);
    CONFCOPY(rateInitialIdx);
    CONFCOPY(modelId);
    for (unsigned ch=0; ch<16; ++ch)
        PwmConfigV6(&old.pwmChannels[ch], &m_config.pwmChannels[ch]);
}

// ========================================================
// V7/V8 Upgrade

void RxConfig::UpgradeEepromV7V8(uint8_t ver)
{
    v7_rx_config_t old;
    m_eeprom->Get(0, old);

    UpgradeUid(old.onLoan ? old.loanUID : nullptr, old.isBound ? old.uid : nullptr);
    m_config.vbat.scale = old.vbatScale;
    CONFCOPY(power);
    CONFCOPY(antennaMode);
    CONFCOPY(forceTlmOff);
    CONFCOPY(rateInitialIdx);
    CONFCOPY(modelId);
    CONFCOPY(serialProtocol);
    CONFCOPY(failsafeMode);

    for (unsigned ch=0; ch<16; ++ch)
    {
        m_config.pwmChannels[ch].raw = old.pwmChannels[ch].raw;
        m_config.pwmChannels[ch].val.failsafe = toFailsafeV10(old.pwmChannels[ch].val.failsafe);
        m_config.pwmChannels[ch].val.inputChannel = old.pwmChannels[ch].val.inputChannel;
        m_config.pwmChannels[ch].val.inverted = old.pwmChannels[ch].val.inverted;
        m_config.pwmChannels[ch].val.mode = toServoOutputModeCurrent(ver, old.pwmChannels[ch].val.mode);
        m_config.pwmChannels[ch].val.narrow = old.pwmChannels[ch].val.narrow;
    }
}

// ========================================================
// V9 Upgrade

static void PwmConfigV9(v9_rx_config_pwm_t const * const old, rx_config_pwm_t * const current)
{
    current->val.failsafe = toFailsafeV10(old->val.failsafe);
    current->val.inputChannel = old->val.inputChannel;
    current->val.inverted = old->val.inverted;
    current->val.mode = toServoOutputModeCurrent(10, old->val.mode);
    current->val.narrow = old->val.narrow;
    current->val.failsafeMode = old->val.failsafeMode;
}

void RxConfig::UpgradeEepromV9V10(uint8_t ver)
{
    v9_rx_config_t old;
    m_eeprom->Get(0, old);

    UpgradeUid(nullptr, old.uid);
    // Version 10 is the main structure, version 11 changes the PWM structure
    if (ver != 10)
    {
        CONFCOPY(serial1Protocol);
        CONFCOPY(vbat.scale);
        CONFCOPY(vbat.offset);
        CONFCOPY(bindStorage);
        CONFCOPY(power);
        CONFCOPY(antennaMode);
        CONFCOPY(forceTlmOff);
        CONFCOPY(rateInitialIdx);
        CONFCOPY(modelId);
        CONFCOPY(serialProtocol);
        CONFCOPY(failsafeMode);
        CONFCOPY(teamraceChannel);
        CONFCOPY(teamracePosition);
        CONFCOPY(teamracePitMode);
        CONFCOPY(targetSysId);
        CONFCOPY(sourceSysId);
    }
    for (unsigned ch=0; ch<16; ++ch)
        PwmConfigV9(&old.pwmChannels[ch], &m_config.pwmChannels[ch]);
}

/**
 * @brief v11 stored the UID unmasked; the layout is otherwise identical to the
 * current version. Re-read the raw struct as-is, Commit() rewrites it masked.
 */
void RxConfig::UpgradeEepromV11()
{
    const uint32_t version = m_config.version;
    m_eeprom->Get(0, m_config);
    m_config.version = version;
}

/**
 * @brief Upgrade UID and flash_discriminator from old config, using onLoanUid if != null
 */
void RxConfig::UpgradeUid(uint8_t *onLoanUid, uint8_t *boundUid)
{
    // Always set the flash_discriminator otherwise the UID might change next reboot
    m_config.flash_discriminator = firmwareOptions.flash_discriminator;
    // Convert to traditional binding
    // On loan? Now you own
    if (onLoanUid)
    {
        memcpy(m_config.uid, onLoanUid, UID_LEN);
    }
    // Compiled in UID? Bind to that
    else if (firmwareOptions.hasUID)
    {
        memcpy(m_config.uid, firmwareOptions.uid, UID_LEN);
    }
    else if (boundUid)
    {
        // keep binding
        memcpy(m_config.uid, boundUid, UID_LEN);
    }
    else
    {
        // No bind
        memset(m_config.uid, 0, UID_LEN);
    }
}

bool RxConfig::GetIsBound() const
{
    if (m_config.bindStorage == BINDSTORAGE_VOLATILE)
        return false;
    return OtaUidIsBound(m_config.uid);
}

bool RxConfig::IsOnLoan() const
{
    if (m_config.bindStorage != BINDSTORAGE_RETURNABLE)
        return false;
    if (!firmwareOptions.hasUID)
        return false;
    return GetIsBound() && memcmp(m_config.uid, firmwareOptions.uid, UID_LEN) != 0;
}

#if defined(PLATFORM_ESP8266)
#define EMPTY_SECTOR ((FS_start - 0x1000 - 0x40200000) / SPI_FLASH_SEC_SIZE) // empty sector before FS area start
static bool erase_power_on_count = false;
static int realPowerOnCounter = -1;
uint8_t
RxConfig::GetPowerOnCounter() const
{
    if (realPowerOnCounter == -1) {
        byte zeros[16];
        ESP.flashRead(EMPTY_SECTOR * SPI_FLASH_SEC_SIZE, zeros, sizeof(zeros));
        realPowerOnCounter = sizeof(zeros);
        for (int i=0 ; i<sizeof(zeros) ; i++) {
            if (zeros[i] != 0) {
                realPowerOnCounter = i;
                break;
            }
        }
    }
    return realPowerOnCounter;
}
#endif

uint32_t
RxConfig::Commit()
{
#if defined(PLATFORM_ESP8266)
    if (erase_power_on_count)
    {
        ESP.flashEraseSector(EMPTY_SECTOR);
        erase_power_on_count = false;
    }
#endif
    if (!m_modified)
    {
        // No changes
        return 0;
    }

    // Write the struct to eeprom with the UID masked under a chip-unique key,
    // so the binding is not readable from a raw flash dump
    rx_config_t stored = m_config;
    VolatileBinding::clearStoredUid(stored);
    const uint32_t seed = configUidKeySeed(stored);
    stored.unused_padding = configUidTag(stored.uid, seed);
    cryptConfigUid(stored.uid, seed);
    m_eeprom->Put(0, stored);
    m_eeprom->Commit();
    memset(&stored, 0, sizeof(stored));

    uint32_t changes = m_modified;
    m_modified = 0;
    return changes;
}

// Setters
void
RxConfig::SetUID(uint8_t uid[UID_LEN])
{
    for (uint8_t i = 0; i < UID_LEN; ++i)
    {
        m_config.uid[i] = uid[i];
    }
    m_modified = EVENT_CONFIG_UID_CHANGED;
}

void
RxConfig::SetPowerOnCounter(uint8_t powerOnCounter)
{
#if defined(PLATFORM_ESP8266)
    realPowerOnCounter = powerOnCounter;
    if (powerOnCounter == 0)
    {
        erase_power_on_count = true;
        m_modified = true;
    }
    else
    {
        byte zeros[16] = {0};
        ESP.flashWrite(EMPTY_SECTOR * SPI_FLASH_SEC_SIZE, zeros, std::min((size_t)powerOnCounter, sizeof(zeros)));
    }
#else
    if (m_config.powerOnCounter != powerOnCounter)
    {
        m_config.powerOnCounter = powerOnCounter;
        m_modified = EVENT_CONFIG_POWER_COUNT_CHANGED;
    }
#endif
}

void
RxConfig::SetModelId(uint8_t modelId)
{
    if (m_config.modelId != modelId)
    {
        m_config.modelId = modelId;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void
RxConfig::SetPower(uint8_t power)
{
    if (m_config.power != power)
    {
        m_config.power = power;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}


void
RxConfig::SetAntennaMode(uint8_t antennaMode)
{
    //0 and 1 is use for gpio_antenna_select
    // 2 is diversity
    if (m_config.antennaMode != antennaMode)
    {
        m_config.antennaMode = antennaMode;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void
RxConfig::SetAntennaGroup(uint8_t antennaGroup)
{
    if (m_config.antennaGroup != antennaGroup)
    {
        m_config.antennaGroup = antennaGroup;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void
RxConfig::SetDefaults(bool commit)
{
    // Reset everything to 0/false and then just set anything that zero is not appropriate
    memset(&m_config, 0, sizeof(m_config));

    m_config.version = RX_CONFIG_VERSION | RX_CONFIG_MAGIC;
    m_config.modelId = 0xff;
    m_config.power = POWERMGNT::getDefaultPower();
    if (GPIO_PIN_ANT_CTRL != UNDEF_PIN)
        m_config.antennaMode = 2; // 2 is diversity
    if (GPIO_PIN_NSS_2 != UNDEF_PIN)
        m_config.antennaMode = 0; // 0 is diversity for dual radio

    for (int ch=0; ch<PWM_MAX_CHANNELS; ++ch)
    {
        uint8_t mode = som50Hz;
        // setup defaults for hardware-defined I2C & Serial pins that are also IO pins
        if (!OPT_PWM_OUT_ONLY && ch < GPIO_PIN_PWM_OUTPUTS_COUNT)
        {
            if (GPIO_PIN_PWM_OUTPUTS[ch] == GPIO_PIN_SCL)
            {
                mode = somSCL;
            }
            else if (GPIO_PIN_PWM_OUTPUTS[ch] == GPIO_PIN_SDA)
            {
                mode = somSDA;
            }
            else if ((GPIO_PIN_RCSIGNAL_RX == U0RXD_GPIO_NUM && GPIO_PIN_PWM_OUTPUTS[ch] == U0RXD_GPIO_NUM) ||
                     (GPIO_PIN_RCSIGNAL_TX == U0TXD_GPIO_NUM && GPIO_PIN_PWM_OUTPUTS[ch] == U0TXD_GPIO_NUM))
            {
                mode = somSerial;
            }
#if defined(PLATFORM_ESP32)
            else if (GPIO_PIN_PWM_OUTPUTS[ch] == GPIO_PIN_SERIAL1_RX)
            {
                mode = somSerial1RX;
            }
            else if (GPIO_PIN_PWM_OUTPUTS[ch] == GPIO_PIN_SERIAL1_TX)
            {
                mode = somSerial1TX;
            }
#endif
        }
        const uint16_t failsafe = ch == 2 ? US_CHANNEL_VALUE_EXT_MIN - US_CHANNEL_VALUE_MIN :
                                            US_CHANNEL_VALUE_CENTER - US_CHANNEL_VALUE_MIN; // ch2 is throttle, failsafe it to 880
        SetPwmChannel(ch, failsafe, ch, false, mode, false);
    }

    m_config.teamraceChannel = AUX7; // CH11

    if (commit)
    {
        // Prevent rebinding to the flashed UID on first boot
        m_config.flash_discriminator = firmwareOptions.flash_discriminator;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
        Commit();
    }
}

void
RxConfig::SetStorageProvider(ELRS_EEPROM *eeprom)
{
    if (eeprom)
    {
        m_eeprom = eeprom;
    }
}

void
RxConfig::SetPwmChannel(uint8_t ch, uint16_t failsafe, uint8_t inputCh, bool inverted, uint8_t mode, uint8_t stretched)
{
    if (ch > PWM_MAX_CHANNELS)
        return;

    rx_config_pwm_t *pwm = &m_config.pwmChannels[ch];
    rx_config_pwm_t newConfig{};
    newConfig.val.failsafe = failsafe;
    newConfig.val.inputChannel = inputCh;
    newConfig.val.inverted = inverted;
    newConfig.val.mode = mode;
    newConfig.val.stretched = stretched;
    if (pwm->raw == newConfig.raw)
        return;

    pwm->raw = newConfig.raw;
    m_modified = EVENT_CONFIG_PWM_CHANGE;
}

void
RxConfig::SetPwmChannelRaw(uint8_t ch, uint32_t raw)
{
    if (ch > PWM_MAX_CHANNELS)
        return;

    rx_config_pwm_t *pwm = &m_config.pwmChannels[ch];
    if (pwm->raw == raw)
        return;

    pwm->raw = raw;
    m_modified = EVENT_CONFIG_PWM_CHANGE;
}

void
RxConfig::SetForceTlmOff(bool forceTlmOff)
{
    if (m_config.forceTlmOff != forceTlmOff)
    {
        m_config.forceTlmOff = forceTlmOff;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void
RxConfig::SetRateInitialIdx(uint8_t rateInitialIdx)
{
    if (m_config.rateInitialIdx != rateInitialIdx)
    {
        m_config.rateInitialIdx = rateInitialIdx;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void RxConfig::SetSerialProtocol(eSerialProtocol serialProtocol)
{
    if (m_config.serialProtocol != serialProtocol)
    {
        m_config.serialProtocol = serialProtocol;
        m_modified = EVENT_CONFIG_SERIAL_CHANGE;
    }
}

#if defined(PLATFORM_ESP32)
void RxConfig::SetSerial1Protocol(eSerial1Protocol serialProtocol)
{
    if (m_config.serial1Protocol != serialProtocol)
    {
        m_config.serial1Protocol = serialProtocol;
        m_modified = EVENT_CONFIG_SERIAL_CHANGE;
    }
}
#endif

void RxConfig::SetTeamraceChannel(uint8_t teamraceChannel)
{
    if (m_config.teamraceChannel != teamraceChannel)
    {
        m_config.teamraceChannel = teamraceChannel;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void RxConfig::SetTeamracePosition(uint8_t teamracePosition)
{
    if (m_config.teamracePosition != teamracePosition)
    {
        m_config.teamracePosition = teamracePosition;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void RxConfig::SetFailsafeMode(eFailsafeMode failsafeMode)
{
    if (m_config.failsafeMode != failsafeMode)
    {
        m_config.failsafeMode = failsafeMode;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void RxConfig::SetBindStorage(rx_config_bindstorage_t value)
{
    if (isArmed || value > BINDSTORAGE_ADMINISTERED)
        return;
    if (m_config.bindStorage != value)
    {
        // If switching away from returnable, revert
        ReturnLoan();
        m_config.bindStorage = value;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void RxConfig::SetTargetSysId(uint8_t value)
{
    if (m_config.targetSysId != value)
    {
        m_config.targetSysId = value;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}
void RxConfig::SetSourceSysId(uint8_t value)
{
    if (m_config.sourceSysId != value)
    {
        m_config.sourceSysId = value;
        m_modified = EVENT_CONFIG_MODEL_CHANGED;
    }
}

void RxConfig::ReturnLoan()
{
    if (IsOnLoan())
    {
        // go back to flashed UID if there is one
        // or unbind if there is not
        if (firmwareOptions.hasUID)
            memcpy(m_config.uid, firmwareOptions.uid, UID_LEN);
        else
            memset(m_config.uid, 0, UID_LEN);

        m_modified = EVENT_CONFIG_UID_CHANGED;
    }
}

#endif
