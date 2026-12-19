#pragma once

#include <stdint.h>

enum rx_config_bindstorage_t : uint8_t {
    BINDSTORAGE_PERSISTENT = 0,
    BINDSTORAGE_VOLATILE = 1,
    BINDSTORAGE_RETURNABLE = 2,
    BINDSTORAGE_ADMINISTERED = 3,
};

namespace VolatileBinding
{
// The live radio UID is separate from the EEPROM config. Scrub the latter
// before any write, including a config upgrade or an unrelated settings save.
template <class Config>
inline bool clearStoredUid(Config &config)
{
    if (config.bindStorage != BINDSTORAGE_VOLATILE)
        return false;

    bool changed = false;
    for (uint8_t &value : config.uid)
    {
        changed |= value != 0;
        value = 0;
    }
    return changed;
}
}
