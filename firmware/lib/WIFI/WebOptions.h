#pragma once

#include <ArduinoJson.h>

namespace WebOptions
{
// The private options cache contains the decoded UID. Never serialize it directly to HTTP.
inline void redact(JsonDocument &options)
{
    options.remove("uid");
    options.remove("uid-obf");
    options.remove("uid-salt");
    options.remove("wifi-password");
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
