#pragma once

// Load the real native handset/publication code before enabling the RMT input.
#include "targets.h"
extern uint32_t nowMs;
#define millis() nowMs
#define micros() (nowMs * 1000U + 7U)
#include "handset.h"
#include "OTA.h"
#include "CRSFHandset.h"
#define PLATFORM_ESP32
#define GPIO_PIN_RCSIGNAL_RX 13
#define PIN_FUNC_SELECT(pin, function) ((void)0)
#define pinMode(pin, mode) ((void)0)
#define gpio_matrix_in(pin, signal, invert) ((void)0)
using std::min;

using gpio_num_t = int;
using rmt_channel_t = int;
using RingbufHandle_t = void *;
constexpr int RMT_CHANNEL_0 = 0;
struct rmt_item32_t { uint16_t duration0, duration1; };
struct rmt_config_t
{
    int clk_div;
    struct { int idle_threshold, filter_ticks_thresh; } rx_config;
};
#define RMT_DEFAULT_CONFIG_RX(pin, channel) rmt_config_t{}
inline void rmt_config(rmt_config_t *) {}
void rmt_driver_install(int, int, int);
void rmt_driver_uninstall(int);
void rmt_get_ringbuf_handle(int, RingbufHandle_t *);
inline void rmt_rx_start(int, bool) {}
void rmt_rx_stop(int);
void *xRingbufferReceive(RingbufHandle_t, size_t *, int);
void vRingbufferReturnItem(RingbufHandle_t, void *);
