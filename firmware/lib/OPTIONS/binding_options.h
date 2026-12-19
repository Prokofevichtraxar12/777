#pragma once

#include <ArduinoJson.h>

namespace BindingOptions
{
// copyArray truncates a long array and leaves the tail of a short one
// untouched. Neither is a usable serialised six-byte identifier or mask.
inline bool validBytes(JsonVariantConst value)
{
    const auto bytes = value.as<JsonArrayConst>();
    if (bytes.size() != 6)
        return false;
    for (JsonVariantConst byte : bytes)
        if (!byte.is<uint8_t>())
            return false;
    return true;
}

inline bool validUid(const JsonDocument &doc)
{
    return validBytes(doc["uid"]) &&
        (!(doc["uid-obf"] | false) || doc["uid-salt"].isNull() || validBytes(doc["uid-salt"]));
}
}
