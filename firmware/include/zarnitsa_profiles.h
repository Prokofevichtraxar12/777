#pragma once

#include "common.h"
#include "OTA.h"
#include "SX1280_Regs.h"

namespace Zarnitsa
{
struct Profile
{
    expresslrs_mod_settings_s mod;
    expresslrs_rf_pref_params_s perf;
};

// Timing estimates for fixed 8-byte LoRa packets, LI 4/8. Keep the
// selected slot rates exact; a reply occupies its own slot, not the gap.
constexpr Profile profile(uint8_t index, expresslrs_RFrates_e rate, uint8_t hz,
                          uint8_t sf, uint8_t preamble, uint32_t airtime,
                          int16_t sensitivity, int8_t up, int8_t down,
                          uint8_t bw, expresslrs_tlm_ratio_e tlm)
{
    return {{index, RadioBandMod::Combined::LORA_2G4, rate, bw, sf,
             SX1280_LORA_CR_LI_4_8, preamble, tlm, hopInterval,
             (int32_t)periodUs(hz), OTA4_PACKET_SIZE, 1},
            {index, sensitivity, airtime, 4000, 2500, 0, 5000, up, down}};
}

constexpr Profile profile800(uint8_t index, expresslrs_RFrates_e rate, uint8_t hz,
                             uint8_t sf, uint8_t preamble, uint32_t airtime,
                             int16_t sensitivity, int8_t up, int8_t down)
{
    return profile(index, rate, hz, sf, preamble, airtime, sensitivity, up, down,
                   SX1280_LORA_BW_0800, TLM_RATIO_1_16);
}

constexpr Profile rate24 = profile800(0, RATE_ZARNITSA_24HZ, 24, SX1280_LORA_SF10, 10,
                                      36960, -121, SNR_SCALE(-3), SNR_SCALE(4.5));
constexpr Profile rate14 = profile800(1, RATE_ZARNITSA_14HZ, 14, SX1280_LORA_SF11, 8,
                                      68781, -124, SNR_SCALE(-4), SNR_SCALE(3.5));
constexpr Profile rate7 = profile800(2, RATE_ZARNITSA_7HZ, 7, SX1280_LORA_SF12, 8,
                                     127336, -127, SNR_SCALE(-5), SNR_SCALE(2.5));
constexpr Profile rate44 = profile800(3, RATE_ZARNITSA_44HZ, 44, SX1280_LORA_SF9, 12,
                                      20410, -118, SNR_SCALE(-2), SNR_SCALE(5.5));
// BW406 doubles the SF12 symbol time: the same waveform class as 7 Hz with
// 2 dB more link budget. Std replies are 1:16, same as the other flight rates.
constexpr Profile rate3 = profile(4, RATE_ZARNITSA_3HZ, 3, SX1280_LORA_SF12, 8,
                                  254672, -129, SNR_SCALE(-5), SNR_SCALE(2.5),
                                  SX1280_LORA_BW_0400, TLM_RATIO_1_16);
// Bind keeps the previous reply ratio. It is not a flight Packet Rate.
constexpr Profile bind50 = profile(0, RATE_LORA_2G4_50HZ, 50, SX1280_LORA_SF8, 12,
                                   10798, -115, SNR_SCALE(-1), SNR_SCALE(6.5),
                                   SX1280_LORA_BW_0800, TLM_RATIO_1_4);

// A single fixed bind waveform on both sides, never a saved Packet Rate.
#ifndef BINDING_RATE
#define BINDING_RATE 50
#endif
#if BINDING_RATE == 50
constexpr Profile bind = bind50;
#elif BINDING_RATE == 44
constexpr Profile bind = rate44;
#elif BINDING_RATE == 24
constexpr Profile bind = rate24;
#elif BINDING_RATE == 14
constexpr Profile bind = rate14;
#elif BINDING_RATE == 7
constexpr Profile bind = rate7;
#else
#error "Unsupported Zarnitsa BINDING_RATE"
#endif

constexpr bool fits(const Profile &p)
{
    return p.perf.TOA + replyDelayUs + 1000U < uint32_t(p.mod.interval);
}
static_assert(OTA4_PACKET_SIZE == 8 && fits(rate24) && fits(rate14) && fits(rate7) && fits(rate44) &&
              fits(rate3) && fits(bind),
              "Insufficient time for the selected packet format and turnaround");
}
