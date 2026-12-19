#pragma once

#include <ArduinoJson.h>
#if defined(ZARNITSA_RADIO_OPTIONS)
#include "zarnitsa_radio_options.h"
#endif

namespace WebOptions
{
#if defined(ZARNITSA_RADIO_OPTIONS)
inline void radioInfo(JsonObject info, JsonVariantConst saved)
{
    info["min"] = ZarnitsaRadio::minMHz;
    info["max"] = ZarnitsaRadio::maxMHz;

    // build_flags.py emits the AUTO_TUNE CSV as ASCII bytes, CUSTOM_FREQ as integers.
    char text[] = {AUTO_TUNE, 0};
    char *next = text;
    ZarnitsaRadio::Values defaults = {};
    for (unsigned i = 0; i < 5; ++i)
    {
        defaults[i] = strtoul(next, &next, 10);
        if (*next == ',')
            ++next;
    }
#if defined(CUSTOM_FREQ)
    constexpr uint16_t base[] = {CUSTOM_FREQ};
    defaults[5] = base[0];
    defaults[6] = base[1];
#endif
    // The CE build can use the full 2100..2700 preset on a 2400..2480 grid.
    for (unsigned i = 1; i < 7; i += 2)
    {
        if (defaults[i] && defaults[i] < ZarnitsaRadio::minMHz)
            defaults[i] = ZarnitsaRadio::minMHz;
        if (defaults[i + 1] > ZarnitsaRadio::maxMHz)
            defaults[i + 1] = ZarnitsaRadio::maxMHz;
    }
    copyArray(defaults, info["defaults"].to<JsonArray>());
    ZarnitsaRadio::Values active;
    if (ZarnitsaGetRadioOverride(active))
        copyArray(active, info["active"].to<JsonArray>());
    if (saved.is<JsonArrayConst>())
        info["saved"] = saved;
}

// A radio operation never merges a stale copy of the other form fields.
inline const char *editRadio(JsonDocument &options, JsonObjectConst changes)
{
    if (changes.size() != 2 || !changes["flash-discriminator"].is<uint32_t>())
        return "Save radio settings separately.";
    if (changes["zn-radio"] == "reset")
    {
        options.remove("zn-radio");
        return nullptr;
    }
    ZarnitsaRadio::Values values;
    if (const char *error = ZarnitsaRadio::read(changes["zn-radio"], values))
        return error;
    copyArray(values, options["zn-radio"].to<JsonArray>());
    return nullptr;
}
#endif

// The private options cache contains the decoded UID. Never serialize it directly to HTTP.
inline void redact(JsonDocument &options)
{
    options.remove("uid");
    options.remove("uid-obf");
    options.remove("uid-salt");
    options.remove("wifi-password");
    options.remove("air-key");
    options.remove("wifi-ap");
}

// Preserve an omitted or empty field. Explicit 4–6 byte values are right-aligned,
// including an intentional all-zero UID used to unbind a receiver.
inline bool readUid(JsonVariantConst value, uint8_t (&uid)[6])
{
    const auto bytes = value.as<JsonArrayConst>();
    if (bytes.size() < 4 || bytes.size() > sizeof(uid))
        return false;

    size_t index = sizeof(uid) - bytes.size();
    memset(uid, 0, index);
    for (JsonVariantConst item : bytes)
    {
        if (!item.is<uint8_t>())
            return false;
        uid[index++] = item.as<uint8_t>();
    }
    return true;
}

inline bool isScalarSetting(JsonVariantConst value)
{
    return value.is<bool>() || value.is<uint32_t>() || value.is<int32_t>();
}

inline void merge(JsonDocument &options, JsonObjectConst changes)
{
    // Only accept existing public settings. In particular, never restore uid-obf
    // from a request or move saved credentials to a different network.
    for (JsonPairConst field : changes)
    {
        const char *key = field.key().c_str();
        if (!strcmp(key, "flash-discriminator") || !strcmp(key, "uid-obf"))
            continue;
        if (isScalarSetting(field.value()) && (isScalarSetting(options[key]) || !strcmp(key, "wifi-on-interval")))
            options[key] = field.value();
    }

    uint8_t uid[6] = {};
    if (readUid(changes["uid"], uid))
    {
        copyArray(uid, options["uid"].to<JsonArray>());
    }
    const char *password = changes["wifi-password"] | "";
    if (*password && (changes["wifi-ssid"].isNull() || changes["wifi-ssid"] == options["wifi-ssid"]))
        options["wifi-password"] = password;
}

inline const char *homePassword(const char *ssid, const char *password, const char *savedSsid, const char *savedPassword)
{
    return !*password && *ssid && !strcmp(ssid, savedSsid) ? savedPassword : password;
}
}
