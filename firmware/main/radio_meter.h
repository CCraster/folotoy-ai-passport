#pragma once
#include <stddef.h>
#include <stdint.h>

#define RADIO_LEVEL_BANDS 18
typedef struct { uint32_t reference; } radio_meter_t;

// 用近期真实信号归一化动态范围；静音保持为零，低电平节目也能显示清楚。
static inline void radio_meter_update(radio_meter_t *meter, const int16_t *pcm, unsigned samples,
                                      uint8_t levels[RADIO_LEVEL_BANDS])
{
    uint32_t means[RADIO_LEVEL_BANDS], peak = 0;
    for (unsigned band = 0; band < RADIO_LEVEL_BANDS; ++band) {
        unsigned first = band * samples / RADIO_LEVEL_BANDS, last = (band + 1) * samples / RADIO_LEVEL_BANDS;
        uint32_t sum = 0;
        for (unsigned i = first; i < last; ++i) sum += pcm[i] < 0 ? -(int32_t)pcm[i] : pcm[i];
        means[band] = last > first ? sum / (last - first) : 0;
        if (means[band] > peak) peak = means[band];
    }
    uint32_t reference = meter->reference * 15 / 16;
    if (reference < 512) reference = 512;
    if (reference < peak) reference = peak;
    meter->reference = reference;
    for (unsigned band = 0; band < RADIO_LEVEL_BANDS; ++band)
        levels[band] = means[band] * 100 / reference;
}
