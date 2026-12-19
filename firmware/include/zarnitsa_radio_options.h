#pragma once

#include <ArduinoJson.h>
#include "zarnitsa_link.h"

namespace ZarnitsaRadio
{
// [AUTO_TUNE channel, pool min/max 1, pool min/max 2, CUSTOM_FREQ min/max]
using Values = uint16_t[7];
constexpr uint16_t minMHz = Zarnitsa::channels == 96 ? 2100 : 2400;
constexpr uint16_t maxMHz = minMHz + Zarnitsa::channels * Zarnitsa::stepHz / 1000000UL;

// Use the compiled grid, never infer a different one from the proposed ranges.
// All centres are fractional MHz, so register rounding cannot cross a boundary.
inline uint32_t bandMask(uint16_t low, uint16_t high)
{
    if (low < minMHz || low >= high || high > maxMHz)
        return 0;
    uint32_t mask = 0;
    for (unsigned ch = 0; ch < Zarnitsa::channels; ++ch)
    {
        const uint32_t hz = Zarnitsa::firstHz + ch * Zarnitsa::stepHz;
        if (hz >= low * 1000000UL && hz <= high * 1000000UL)
            mask |= 1UL << (ch * 24 / Zarnitsa::channels);
    }
    return mask;
}

// Check both the web input and LittleFS at boot, before FHSS is initialised.
inline const char *read(JsonVariantConst value, Values &out)
{
    const auto fields = value.as<JsonArrayConst>();
    if (fields.size() != 7)
        return "Expected seven radio settings.";
    Values v;
    unsigned i = 0;
    for (JsonVariantConst item : fields)
    {
        if (!item.is<uint16_t>())
            return "Use non-negative whole numbers for all radio settings.";
        v[i++] = item.as<uint16_t>();
    }
    if (v[0] != 0 && v[0] != 17 && (v[0] < 6 || v[0] > 12))
        return "Choose Off, CH6 through CH12, or Always Auto.";
#if defined(ZN_SNAPSHOT)
    if (v[0] == 9)
        return "Snapshot CH9 only has two positions. Choose another channel.";
#endif

    constexpr uint32_t sync = 1UL << 12; // bin of the permanent midpoint hop
    const uint32_t first = bandMask(v[1], v[2]);
    const uint32_t second = bandMask(v[3], v[4]);
    if (!first || ((v[3] || v[4]) && !second))
        return "Each pool range must be inside the grid and contain a channel centre. Use 0,0 to omit range 2.";
    if (__builtin_popcount(first | second | sync) < 4)
        return "The combined pool needs at least four sub-bands including SYNC.";
    if ((v[5] || v[6]) && __builtin_popcount(bandMask(v[5], v[6]) | sync) < 4)
        return "CUSTOM_FREQ needs four sub-bands including SYNC inside the grid, or 0,0 for the full grid.";

    memcpy(out, v, sizeof(v));
    return nullptr;
}
}
