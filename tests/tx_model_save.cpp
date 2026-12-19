// Run the actual ESP32 TxConfig load/commit path against an in-memory NVS.
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>

class String;
struct mbedtls_md5_context {};
void mbedtls_md5_init(...) {}
void mbedtls_md5_update_ret(...) {}
void mbedtls_md5_finish_ret(...) {}
void mbedtls_md5_free(...) {}

struct portMUX_TYPE {};
#define portMUX_INITIALIZER_UNLOCKED {}
static bool locked;
void portENTER_CRITICAL(portMUX_TYPE *) { assert(!locked); locked = true; }
void portEXIT_CRITICAL(portMUX_TYPE *) { assert(locked); locked = false; }
#define portENTER_CRITICAL_SAFE portENTER_CRITICAL
#define portEXIT_CRITICAL_SAFE portEXIT_CRITICAL

using esp_err_t = int;
using nvs_handle = int;
enum { ESP_OK, ESP_ERR_NVS_NO_FREE_PAGES, ESP_ERR_NVS_NEW_VERSION_FOUND, NVS_READWRITE };
#define ESP_ERROR_CHECK(call) assert((call) == ESP_OK)
int nvs_flash_init() { return ESP_OK; }
int nvs_flash_erase() { std::abort(); }
int nvs_open(const char *, int, nvs_handle *handle) { *handle = 1; return ESP_OK; }

static std::map<std::string, uint32_t> saved, pending;
static unsigned writes, commits;
static bool failWrite, failCommit;
static void (*duringWrite)();
static void (*duringCommit)();

template<typename T>
int nvs_get(nvs_handle, const char *key, T *value)
{
    if (!saved.count(key))
        return -1;
    *value = saved.at(key);
    return ESP_OK;
}
#define nvs_get_u32 nvs_get
#define nvs_get_u8 nvs_get

int nvs_set_u32(nvs_handle, const char *key, uint32_t value)
{
    assert(!locked);
    ++writes;
    if (failWrite)
        return -1;
    pending[key] = value;
    if (duringWrite)
    {
        auto callback = duringWrite;
        duringWrite = nullptr;
        callback();
    }
    return ESP_OK;
}
#define nvs_set_u8 nvs_set_u32

int nvs_commit(nvs_handle)
{
    assert(!locked);
    ++commits;
    if (failCommit)
        return -1;
    for (const auto &item : pending)
        saved[item.first] = item.second;
    pending.clear();
    if (duringCommit)
        duringCommit();
    return ESP_OK;
}

#include "../firmware/lib/CONFIG/config.cpp"

TxConfig config;
firmware_options_t firmwareOptions{};
bool isArmed = false;
void saveOptions() {}
bool OtaUidIsBound(const uint8_t *) { return false; }
uint8_t enumRatetoIndexSafe(expresslrs_RFrates_e) { return 0; }
PowerLevels_e POWERMGNT::getDefaultPower() { return PWR_10mW; }

int main()
{
#if defined(ZARNITSA_SLOW_LINK)
    const char *keyA = "znmod3", *keyB = "znmod63";
    saved["model3"] = 0x12345678; // Stock rollback record
#else
    const char *keyA = "model3", *keyB = "model63";
#endif
    model_config_t a{}, b{};
    a.rate = 2;
    a.modelMatch = true;
    b.power = PWR_250mW;
    saved["tx_version"] = TX_CONFIG_MAGIC | TX_CONFIG_VERSION;
    saved[keyA] = Model_to_U32(&a);
    saved[keyB] = Model_to_U32(&b);

    config.Load();
    config.SetModelId(3);
    config.SetTlm(TLM_RATIO_1_8);
    config.SetModelId(63);
    assert(config.IsModified() && !writes && !commits);
    assert(config.Commit() == EVENT_CONFIG_MODEL_CHANGED);
    a.tlm = TLM_RATIO_1_8;
    assert(saved.at(keyA) == Model_to_U32(&a));
    assert(saved.at(keyB) == Model_to_U32(&b) && writes == 1);
    assert(!config.IsModified() && !config.Commit() && commits == 1);
    TxConfig reboot;
    reboot.Load();
    assert(reboot.GetModelConfig(3).tlm == TLM_RATIO_1_8);

    // Coalesce repeated edits. Even edits to records in flight belong to the next commit.
    config.SetTlm(TLM_RATIO_1_8);
    config.SetTlm(TLM_RATIO_1_16);
    config.SetModelId(3);
    config.SetTlm(TLM_RATIO_1_4);
    duringWrite = [] {
        assert(config.IsModified()); // A pending reboot must still wait.
        config.SetTlm(TLM_RATIO_1_2);
        config.SetModelId(63);
        config.SetPower(PWR_500mW);
        assert(!config.Commit()); // A second writer cannot overtake this batch.
    };
    duringCommit = [] {
        config.SetModelId(0);
        config.SetFanMode(2);
    };
    assert(config.Commit() == EVENT_CONFIG_MODEL_CHANGED);
    duringCommit = nullptr;
    a.tlm = TLM_RATIO_1_4;
    b.tlm = TLM_RATIO_1_16;
    assert(saved.at(keyA) == Model_to_U32(&a) && saved.at(keyB) == Model_to_U32(&b));
    assert(writes == 3 && config.IsModified());
    assert(config.Commit() == (EVENT_CONFIG_MODEL_CHANGED | EVENT_CONFIG_FAN_CHANGED));
    a.tlm = TLM_RATIO_1_2;
    b.power = PWR_500mW;
    assert(saved.at(keyA) == Model_to_U32(&a) && saved.at(keyB) == Model_to_U32(&b));
    assert(saved.at("fan") == 2 && !config.IsModified() && !config.Commit() && commits == 3);

    // A failed key write or NVS flush must not report success, lose an
    // intervening edit, or allow an immediate retry in the main loop.
    config.SetModelId(3);
    config.SetPower(PWR_25mW);
    failWrite = true;
    assert(!config.Commit() && config.IsModified() && !config.CommitReady(999));
    assert(saved.at(keyA) == Model_to_U32(&a));
    failWrite = false;
    failCommit = true;
    assert(config.CommitReady(1000) && !config.Commit() && config.IsModified());
    config.SetPower(PWR_50mW);
    config.SetModelId(63);
    config.SetPower(PWR_100mW);
    failCommit = false;
    assert(config.CommitReady(1000) && config.Commit() == EVENT_CONFIG_MODEL_CHANGED);
    a.power = PWR_50mW;
    b.power = PWR_100mW;
    assert(saved.at(keyA) == Model_to_U32(&a) && saved.at(keyB) == Model_to_U32(&b));
    assert(!config.IsModified() && config.CommitReady(0));

    // Factory defaults must also write slots whose fields all default to zero.
    config.SetDefaults(true);
    assert(!saved.at(keyA) && !saved.at(keyB) && !config.IsModified());
#if defined(ZARNITSA_SLOW_LINK)
    assert(saved.at("model3") == 0x12345678);

    // All 16 values of the stored nibble: unsupported legacy values read
    // as Std, but submitting them must not overwrite an explicit choice.
    for (uint8_t value = 0; value < 16; ++value)
    {
        a.tlm = value;
        saved[keyA] = Model_to_U32(&a);
        TxConfig loaded;
        loaded.Load();
        loaded.SetModelId(3);
        const bool supported = value == 0 || (value >= 5 && value <= 8);
        assert(TxConfig::IsTlmSupported(value) == supported);
        assert(loaded.GetTlm() == (supported ? value : TLM_RATIO_STD));
        loaded.SetTlm(TLM_RATIO_1_8);
        loaded.SetTlm(value);
        assert(loaded.GetTlm() == (supported ? value : TLM_RATIO_1_8));
    }
#endif
}
