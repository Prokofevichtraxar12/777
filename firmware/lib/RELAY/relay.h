#pragma once

#include <stdint.h>

// RELAY: drives the onboard LED and button pads as AUX-controlled outputs.
// Config string (build_flags.py converts it to ASCII codes):
//   -DRELAY="btnCh,btnPos,btnMode,ledCh,ledPos,ledMode"
// btnCh/ledCh : 1-16 = RC channel number, 0 = output disabled
// btnPos/ledPos: posCount*10 + activePosition (e.g. 31 = 3-pos switch, position 1)
// btnMode/ledMode: 0 = active-high while the position is selected, 1 = inverted

#if defined(RELAY)

typedef struct
{
    uint8_t channel;    // 0 = disabled, 1..16 = CH1..CH16
    uint8_t posCount;   // number of switch positions
    uint8_t activePos;  // 1-based position that turns the output on
    uint8_t inverted;
} relay_output_t;

typedef struct
{
    relay_output_t button;
    relay_output_t led;
} relay_config_t;

extern const relay_config_t relayConfig;

// Available before devicesInit(), which runs before Relay_Init().
bool Relay_OwnsPin(int pin);
void Relay_Init();
void Relay_Update(uint32_t now);

#else

static inline bool Relay_OwnsPin(int) { return false; }
static inline void Relay_Init() {}
static inline void Relay_Update(uint32_t now) {}

#endif
