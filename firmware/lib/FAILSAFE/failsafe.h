#pragma once

#include <stdint.h>

// Compatibility only. Never promote a cached channel snapshot to a new RC
// frame or change live controls: the serial driver and FC own loss handling.
#if defined(FAILSAFE) && defined(TARGET_RX)
#pragma message("FAILSAFE hold/overrides are inactive; configure and verify flight-controller failsafe")
#endif
static inline void Failsafe_Init() {}
static inline void Failsafe_Update(uint32_t) {}
